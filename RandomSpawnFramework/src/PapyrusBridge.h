#pragma once

// Global native functions of the Papyrus script "RandomSpawnFramework".
namespace RSF::PapyrusBridge
{
	inline constexpr std::int32_t kApiVersion = 1;
	bool Register(RE::BSScript::IVirtualMachine* a_vm);
}
