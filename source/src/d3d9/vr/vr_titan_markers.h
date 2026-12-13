#pragma once

#include <cstdint>

namespace dxvk {

  // 25/10: the map markers of the Mojave (WastelandNV) in FalloutNV.esm, read offline by
  // fnv-re/map/markers_header.py: their references' form ids (the names are only for reading)
  constexpr uint32_t VrTitanMapMarkers[] = {
    0x00090A7B,  // Ranger Station Charlie
    0x00090A7C,  // Gibson Scrap Yard
    0x00090A7D,  // Clark Field
    0x00092898,  // REPCONN Test Site
    0x0009289B,  // Novac
    0x000CDA74,  // Hidden Valley
    0x000CDEF9,  // REPCONN Headquarters
    0x000CDEFA,  // Nellis Air Force Base
    0x000CDEFB,  // Black Mountain
    0x000CDEFC,  // Vault 34
    0x000CDEFD,  // HELIOS One
    0x000CDEFF,  // Lake Las Vegas
    0x000CDF00,  // Vault 11
    0x000CDF01,  // Gypsum Train Yard
    0x000CDF02,  // Camp Searchlight
    0x000CDF03,  // Techatticup Mine
    0x000CDF04,  // Nelson
    0x000CDF05,  // Camp Golf
    0x000CDF06,  // Boulder City
    0x000CDF07,  // Boulder Beach Campground
    0x000CDF08,  // Camp Forlorn Hope
    0x000CDF0A,  // Bitter Springs
    0x000CDF0C,  // Camp Guardian
    0x000CDF0D,  // The Fort
    0x000CDF13,  // Nipton
    0x000CDF17,  // Quarry Junction
    0x000CDF24,  // Vault 22
    0x000CDF46,  // Primm
    0x000CDF4F,  // Mojave Outpost
    0x000CDF51,  // Goodsprings
    0x000CDF52,  // Vault 19
    0x000CDF53,  // Red Rock Canyon
    0x000CDF54,  // Spring Mt. Ranch State Park
    0x000CDF57,  // Jacobstown
    0x000D793D,  // NCR Correctional Facility
    0x000E3938,  // Goodsprings Source
    0x000E3939,  // California Sunset Drive-in
    0x000E393A,  // Emergency Service Railyard
    0x000E62DF,  // Sloan
    0x000E7795,  // 188 Trading Post
    0x000E7D95,  // El Dorado Dry Lake
    0x000E7E14,  // El Dorado Substation
    0x000E834C,  // Great Khan Encampment
    0x000EC348,  // Scorpion Gulch
    0x000EEA83,  // East Pump Station
    0x000EEC30,  // Crimson Caravan Company
    0x000EEEE8,  // El Rey Motel
    0x000EF20F,  // Ranger Morales' Corpse
    0x000F05DB,  // New Vegas Medical Clinic
    0x000F089D,  // West Pump Station
    0x000F2EA8,  // Gun Runners
    0x000F3088,  // Aerotech Office Park
    0x000F33C4,  // NCR Sharecropper Farms
    0x000F33C6,  // Monte Carlo Suites
    0x000F3775,  // Camp McCarran
    0x000F4833,  // South Cistern
    0x000F4BFF,  // H&H Tools Factory
    0x000F4CBD,  // Grub n' Gulp Rest Stop
    0x000F81C2,  // Samson Rock Crushing Plant
    0x000FF86A,  // New Vegas Steel
    0x00100636,  // Crashed B-29
    0x00103FE0,  // Ant Mound
    0x001043DA,  // Sunset Sarsaparilla Headquarters
    0x001088F6,  // Goodsprings Cemetery
    0x0010C6C7,  // Lake Mead Cave
    0x0010C6C8,  // Wolfhorn Ranch
    0x0010C6C9,  // Broc Flower Cave
    0x0010C6CB,  // Mountain Shadows Campground
    0x0010C6CC,  // Deserted Shack
    0x00110D8A,  // Ranger Station Bravo
    0x00110D8C,  // Ranger Station Alpha
    0x001124B4,  // Ranger Station Delta
    0x001132CB,  // Ranger Station Echo
    0x00126F4D,  // Ranger Station Foxtrot
    0x0012B3C7,  // Cottonwood Cove
    0x00133EE1,  // Bitter Springs Recreation Area
    0x00135E5F,  // Hoover Dam
    0x00136A0E,  // Callville Bay
    0x001370DC,  // Coyote Tail Ridge
    0x00138142,  // The Thorn
    0x0013849E,  // Legion Raid Camp
    0x001392C4,  // Cottonwood Overlook
    0x0013A66A,  // Freeside's North Gate
    0x0013C6D5,  // Bonnie Springs
    0x0013C8BE,  // Guardian Peak
    0x0013E2A3,  // North Vegas Square
    0x0013E74E,  // Searchlight Airport
    0x00145D50,  // Ivanpah Dry Lake
    0x0014666F,  // Hidden Supply Cave
    0x00148268,  // Charleston Cave
    0x00151CFB,  // Whittaker Farmstead
    0x00151CFD,  // Hunter's Farm
    0x00151FED,  // Nipton Road Reststop
    0x00152160,  // Crescent Canyon West
    0x00152161,  // Crescent Canyon East
    0x001525E4,  // Allied Technologies Offices
    0x00152967,  // Jean Sky Diving
    0x001531FB,  // Goodsprings Cave
    0x001531FD,  // Lone Wolf Radio
    0x001531FF,  // The Devil's Gullet
    0x00153401,  // The Devil's Throat
    0x00153402,  // Ivanpah Race Track
    0x00153403,  // Nevada Highway Patrol Station
    0x00153405,  // Mesquite Mountains Crater
    0x00153407,  // Morning Star Cavern
    0x0015354F,  // Powder Ganger Camp North
    0x00153550,  // Powder Ganger Camp South
    0x00153551,  // Powder Ganger Camp East
    0x00153552,  // Powder Ganger Camp West
    0x001536D7,  // The Prospector's Den
    0x00153770,  // Cottonwood Crater
    0x00153906,  // Mesquite Mountains Camp Site
    0x00153941,  // Bradley's Shack
    0x00153942,  // Nipton Road Pit Stop
    0x00153C69,  // Jack Rabbit Springs
    0x00154618,  // Brewer's Beer Bootlegging
    0x0015461A,  // Crashed Vertibird
    0x0015461B,  // Old Nuclear Test Site
    0x0015461D,  // Sniper's Nest
    0x00154624,  // Matthews Animal Husbandry Farm
    0x00154921,  // Smith Mesa Prospector Camp
    0x00154929,  // Blue Paradise Vacation Rentals
    0x0015492C,  // Wrecked Highwayman
    0x001549CD,  // Fire Root Cavern
    0x001549D3,  // Snyder Prospector Camp
    0x00154A65,  // Raided Farmstead
    0x00154A69,  // Coyote Den
    0x00154B34,  // Harper's Shack
    0x00154BAC,  // Walking Box Cavern
    0x00154CF0,  // Coyote Mines
    0x00154F8D,  // Cliffside Prospector Camp
    0x00154FB9,  // Cannibal Johnson's Cave
    0x00154FC3,  // Lucky Jim Mine
    0x001558AA,  // Abandoned BoS Bunker
    0x001558AD,  // Searchlight East Gold Mine
    0x001558AF,  // Searchlight North Gold Mine
    0x00155952,  // Southern Nevada Wind Farm
    0x00155953,  // El Dorado Gas & Service
    0x00155A58,  // Horowitz Farmstead
    0x00155A59,  // Poseidon Gas Station
    0x00155A5A,  // Black Rock Cave
    0x00155E0A,  // Highway 95 Viper's Encampment
    0x00155E0B,  // Toxic Dump Site
    0x00155E0C,  // Cazador Nest
    0x00156003,  // Brooks Tumbleweed Ranch
    0x00156B16,  // Junction 15 Railway Station
    0x00156B19,  // Fisherman's Pride Shack
    0x00156B1A,  // Scavenger Platform
    0x001578E8,  // Tribal Village
    0x001578EE,  // Cap Counterfeiting Shack
    0x001578EF,  // Ruby Hill Mine
    0x001578F0,  // Silver Peak Mine
    0x001578F1,  // Fields' Shack
    0x00157F7A,  // NCR Ranger Safehouse
    0x00157F7B,  // Brotherhood of Steel Safehouse
    0x00157F7C,  // Caesar's Legion Safehouse
    0x00157F7D,  // Northern Passage
    0x00157F7E,  // Canyon Wreckage
    0x00158426,  // Followers Safehouse
    0x00159AC5,  // Mojave Drive-in
    0x0015A2E2,  // Bloodborne Cave
    0x0015A2E6,  // Remnants Bunker
    0x0015A6A4,  // Raul's Shack
    0x0015A943,  // Mole Rat Ranch
    0x0015BD44,  // Primm Pass
    0x0015C452,  // Dead Wind Cavern
    0x0015CC85,  // The Basincreek Building
    0x0015DA09,  // Nellis Array
    0x0015DA0A,  // Nellis Hangars
    0x0015E3FD,  // Nopah Cave
    0x0015E869,  // Cassidy Caravans Wreckage
    0x0015E86B,  // Griffin Wares Sacked Caravan
    0x0015E86D,  // Durable Dunn's Sacked Caravan
    0x0015E8A8,  // Makeshift Great Khan Camp
    0x0015E8A9,  // Legate's Camp
    0x0015E8AA,  // Follower's Outpost
    0x0015E8AC,  // Freeside's East Gate
    0x0015E8AF,  // Red Rock Drug Lab
    0x0015E8B0,  // Chance's Map
    0x0015EC3D,  // South Vegas Ruins West Entrance
    0x0015EC3E,  // South Vegas Ruins East Entrance
    0x0015EC59,  // Westside South Entrance
    0x0015EC5A,  // Westside West Entrance
    0x0015FF51,  // Jimmy's Well
    0x00167D9A,  // Yangtze Memorial
    0x001715C6,  // Neil's Shack
  };

}
