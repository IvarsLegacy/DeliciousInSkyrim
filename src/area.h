#pragma once

// 18.12.2026 (user: "everything that polls all the time is bad"): the Delicious heartbeats only run where they are needed.
//   Home = our interior cells (restaurant, kitchen, cellar) or the garden worldspace: restaurant heartbeat, processing tick.
//   Ours = home or the forest worldspaces (day / night): forest progress, Lumi's fast tick, dungeon story hints.
// The flags follow the player's cell-change event and the game load; background threads sleep on a condition variable instead
// of polling. After leaving, the ticks run on for a few seconds so HUD lines and helpers can clean up.
namespace DIS::Area
{
	void          Install();      // once: player cell event sink
	void          Refresh();      // game thread: recompute from the player's current cell (cell event, game load)
	bool          Home();         // any thread (true for a few seconds after leaving as well)
	bool          Ours();         // any thread (true for a few seconds after leaving as well)
	void          WaitHome();     // background threads: block until Home()
	void          WaitOurs();     // background threads: block until Ours()
	void          WaitOursOrWake();   // block until Ours() or a Wake() (no timeout)
	void          SetDungeon(bool run);   // a food dungeon run counts as Delicious area (Lumi, story at full pace)
	void          Wake();         // wake sleepers (e.g. a story event away from home)
	// 23.12.2026 start quest on the road (DIS_MQ00): while on, every cell change of the player wakes the sleeping story ticker
	// once (start condition / Lumi at the crossroads); off as soon as the quest is done
	void          SetCellWake(bool on);
	std::uint32_t EnterCount();   // increments on each arrival home
}
