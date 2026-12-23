#pragma once
// 14.12.2026 (user): water for the restaurant - carried with a bucket from the well / rain barrels of the garden into the water cask
// of the kitchen. The cask content is the ingredient "water" (stock, 3 stars); broths, porridge, tea, brews and "Fresh Water" use it.
// State lives in State::flags["water"] (bucket, well, rain barrel levels), so the save layout does not change.
namespace DIS::Water
{
	constexpr int kStar = 3;   // water always counts as 3 stars (weight 0 in recipes: it never changes a dish's stars)

	void        Tick();                                   // rain fills the barrels, the well recovers, a spring cistern refills
	std::string FromSource(RE::TESObjectREFR* src);       // well / rain barrel / pond: watering can + bucket (one message)
	std::string Pour();                                   // into the kitchen water cask (water casks or, without one, the sink)
	bool        HasBucket();                              // the player carries the bucket (taken at the water cask)
	double      Bucket();
	int         BucketCap();
	int         TankCap();
	int         Tank();
	json        HudJson();                                // {bucket, bucketCap, tank, tankCap}
	json        PageJson();                               // kitchen page / ledger
}
