#include "Serialization.h"
#include "DeferredDeleter.h"
#include "Settings.h"
#include "SpawnRegistry.h"

namespace RSF
{
	namespace
	{
		bool WriteString(SKSE::SerializationInterface* a_i, const std::string& a_s)
		{
			auto len = static_cast<std::uint16_t>((std::min)(a_s.size(), static_cast<std::size_t>(0xFFFF)));
			return a_i->WriteRecordData(len) && (len == 0 || a_i->WriteRecordData(a_s.data(), len));
		}

		bool ReadString(SKSE::SerializationInterface* a_i, std::string& a_s)
		{
			std::uint16_t len = 0;
			if (!a_i->ReadRecordData(len)) return false;
			a_s.resize(len);
			return len == 0 || a_i->ReadRecordData(a_s.data(), len) == len;
		}

		template <class T>
		bool Read(SKSE::SerializationInterface* a_i, T& a_v)
		{
			return a_i->ReadRecordData(&a_v, static_cast<std::uint32_t>(sizeof(T))) == sizeof(T);
		}
	}

	void SpawnRegistry::Save(SKSE::SerializationInterface* a_i)
	{
		std::scoped_lock l(lock);
		if (!a_i->OpenRecord(Serialization::kRecordStates, Serialization::kVersion)) {
			logger::error("co-save: could not open record");
			return;
		}
		std::vector<ProfileState*> states;
		for (auto& [k, s] : _states)
			if (s->generation > 0 || !s->records.empty()) states.push_back(s.get());
		a_i->WriteRecordData(static_cast<std::uint32_t>(states.size()));
		for (auto s : states) {
			WriteString(a_i, s->name);
			a_i->WriteRecordData(s->generation);
			a_i->WriteRecordData(s->genStartHours);
			a_i->WriteRecordData(static_cast<std::uint8_t>(s->active ? 1 : 0));
			WriteString(a_i, s->activeEvent);
			a_i->WriteRecordData(static_cast<std::uint32_t>(s->records.size()));
			std::size_t perState[4]{};
			for (const auto& r : s->records) {
				WriteString(a_i, r.sub);
				a_i->WriteRecordData(r.marker);
				a_i->WriteRecordData(r.base);
				a_i->WriteRecordData(r.index);
				a_i->WriteRecordData(static_cast<std::uint8_t>(r.state));
				a_i->WriteRecordData(r.ref);
				a_i->WriteRecordData(r.offX);
				a_i->WriteRecordData(r.offY);
				a_i->WriteRecordData(r.offZ);
				a_i->WriteRecordData(r.angleZ);
				perState[static_cast<int>(r.state) & 3]++;
			}
			RSF_LOG(kSerialization, "co-save: wrote '{}' gen {} start {:.2f} active {} records {} (pending {}, active {}, consumed {}, lost {})", s->name,
				s->generation, s->genStartHours, s->active, s->records.size(), perState[0], perState[1], perState[2], perState[3]);
		}
	}

	void SpawnRegistry::Load(SKSE::SerializationInterface* a_i, std::uint32_t a_version, std::uint32_t)
	{
		std::scoped_lock l(lock);
		if (a_version != 1 && a_version != Serialization::kVersion) {
			logger::error("co-save: record version {} not supported (expected 1..{}) - state ignored", a_version, Serialization::kVersion);
			return;
		}
		std::uint32_t count = 0;
		if (!Read(a_i, count)) return;
		for (std::uint32_t p = 0; p < count; ++p) {
			std::string   name;
			std::uint32_t gen = 0, n = 0;
			float         start = -1.0f;
			std::uint8_t  active = 0;
			std::string   event;
			if (!ReadString(a_i, name) || !Read(a_i, gen) || !Read(a_i, start) || !Read(a_i, active) || (a_version >= 2 && !ReadString(a_i, event)) ||
				!Read(a_i, n)) {
				logger::error("co-save: truncated profile header - rest ignored");
				break;
			}
			auto& st = State(name);
			st.activeEvent = event;
			st.generation = gen;
			st.genStartHours = start;
			st.active = active != 0;
			st.records.clear();
			std::size_t dropped = 0, refLost = 0;
			bool        ok = true;
			for (std::uint32_t i = 0; i < n; ++i) {
				SpawnRecord  r;
				std::uint8_t state = 0;
				if (!ReadString(a_i, r.sub) || !Read(a_i, r.marker) || !Read(a_i, r.base) || !Read(a_i, r.index) || !Read(a_i, state) ||
					!Read(a_i, r.ref) || !Read(a_i, r.offX) || !Read(a_i, r.offY) || !Read(a_i, r.offZ) || !Read(a_i, r.angleZ)) {
					ok = false;
					break;
				}
				r.state = static_cast<SpawnState>(state <= 3 ? state : 0);
				RE::FormID marker = 0, base = 0, ref = 0;
				if (!a_i->ResolveFormID(r.marker, marker) || !a_i->ResolveFormID(r.base, base)) {
					++dropped;  // plugin of marker or base was removed
					continue;
				}
				r.marker = marker;
				r.base = base;
				if (r.ref) {
					if (a_i->ResolveFormID(r.ref, ref))
						r.ref = ref;
					else {
						r.ref = 0;
						++refLost;
					}
				}
				st.records.push_back(std::move(r));
			}
			RSF_LOG(kSerialization, "co-save: read '{}' gen {} start {:.2f} active {} records {} ({} dropped: plugin missing, {} ref ids unresolved)", name, gen, start,
				st.active, st.records.size(), dropped, refLost);
			if (!ok) {
				logger::error("co-save: truncated record list of '{}' - rest ignored", name);
				break;
			}
		}
		RebuildIndex();
	}

	namespace Serialization
	{
		void Install()
		{
			auto s = SKSE::GetSerializationInterface();
			s->SetUniqueID(kUniqueID);
			s->SetSaveCallback([](SKSE::SerializationInterface* a_i) {
				SpawnRegistry::Get().Save(a_i);
				DeferredDeleter::Save(a_i);
			});
			s->SetLoadCallback([](SKSE::SerializationInterface* a_i) {
				std::uint32_t type, version, length;
				while (a_i->GetNextRecordInfo(type, version, length)) {
					if (type == kRecordStates)
						SpawnRegistry::Get().Load(a_i, version, length);
					else if (type == kRecordDeferred)
						DeferredDeleter::Load(a_i, version);
					else
						logger::warn("co-save: unknown record type {:08X} skipped", type);
				}
			});
			s->SetRevertCallback([](SKSE::SerializationInterface*) {
				RSF_LOG(kSerialization, "co-save: revert - all profile states cleared");
				SpawnRegistry::Get().Clear();
				DeferredDeleter::Revert();
			});
		}
	}
}
