#pragma once
// More traffic and more of the rare cars ([traffic] in coop.ini).
//
// The game makes a random car (CCarCtrl::GenerateOneRandomCar, 0x430050) while the cars about are fewer than both
// MaxNumberOfCarsInUse (12) and the zone's share of the hour (CPopCycle's other, cop, gang and dealer cars, 3 to 18),
// each times the density. The cars about are the random ones, the police, ambulances, fire engines and the mission cars.
// Measured in a game with three partners (30.12): 5 to 16 random cars, the zone's 6 to 12 deciding, and 1 to 3 mission
// cars that were the other players' cars here (a copy of another game's car is a mission car, Vehicles::Protect).
//
// Here both limits go up by `density`, and the copies are left out of the mission cars while the game makes its own:
// each game's traffic is its own player's, as it is the others'. The game itself measures its limit against
// MaxNumberOfCarsInUse elsewhere too (its ambulances and fire engines, CCarCtrl::GenerateEmergencyServicesCar; the people
// it adds, CPopulation::AddToPopulation): that one is 12 x density all the time.
//
// Which car comes is a pick among the models in memory, weighted by vehicles.ide's frq (CLoadedCarGroup::PickRandomCar,
// the only reader of CVehicleModelInfo::m_nFrq): 10 for most, 4 to 7 for the sports cars, the stretch, the camper.
// Those below 10 weigh `rareCars` times more, up to 10; 0 (never in traffic) stays 0.

namespace coop::traffic {

// CCarCtrl::GenerateRandomCars with the limits above; `generate` is the game's own
void Generate(void (*generate)());

// the models' weights (once their file is read, again after a change of the setting)
void ApplyRareCars();

}  // namespace coop::traffic
