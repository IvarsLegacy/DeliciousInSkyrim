#pragma once

// Delicious in Skyrim - block 7: Prisma view of the skill tree "Lumi's Lessons" (radial). Learning only when opened through Lumi;
// the restaurant book opens it for viewing. Controller: left stick between nodes, D-pad up/down, A learn, B close; mouse; keyboard
// arrows / WASD, Enter, Insert / Esc.
namespace DIS::SkillsUI
{
	void Init();
	bool IsOpen();
	bool Open(bool learnMode);
	void Close();
	void RefreshIfOpen();
}
