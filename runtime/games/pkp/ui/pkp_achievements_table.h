// SPDX-License-Identifier: GPL-3.0-or-later
// Every achievement, declared once: what the game counts (Metric of pkp_achievements.cpp), id, title, goal, target. The game includes this
// file; the phone app (Achievements.kt, from its assets) reads its rows as text.
// So a row stays on one line, and what follows its first comma is a JSON array without the brackets.
//   id      its key in achievements.ini: never changed or used again for another goal
//   goal    one plain sentence
// No #pragma once: included once per use, with ACHIEVEMENT defined.

ACHIEVEMENT(PlayHours, "play_1h", "Settling In", "Play for 1 hour.", 1)
ACHIEVEMENT(PlayHours, "play_10h", "Regular", "Play for 10 hours.", 10)
ACHIEVEMENT(PlayHours, "play_50h", "Old Friend of the Island", "Play for 50 hours.", 50)
ACHIEVEMENT(Items, "items_50", "First Finds", "Find 50 different items.", 50)
ACHIEVEMENT(Items, "items_500", "Collector", "Find 500 different items.", 500)
ACHIEVEMENT(Items, "items_2000", "Treasure Trove", "Find 2000 different items.", 2000)
ACHIEVEMENT(CreaturesMet, "met_10", "Friendly Faces", "Meet 10 creatures.", 10)
ACHIEVEMENT(CreaturesMet, "met_50", "Whole Neighbourhood", "Meet 50 creatures.", 50)
ACHIEVEMENT(CreatureList, "dex_25", "Field Notes", "Fill in 25 creature list entries.", 25)
ACHIEVEMENT(CreatureList, "dex_100", "Field Guide", "Fill in 100 creature list entries.", 100)
ACHIEVEMENT(Habitats, "habitats_10", "Explorer", "Find 10 habitats.", 10)
ACHIEVEMENT(Habitats, "habitats_75", "Cartographer", "Find 75 habitats.", 75)
ACHIEVEMENT(Dishes, "dishes_1", "First Course", "Cook your first dish.", 1)
ACHIEVEMENT(Dishes, "dishes_20", "Head Chef", "Cook 20 different dishes.", 20)
ACHIEVEMENT(Recipes, "recipes_50", "Handy", "Know 50 recipes.", 50)
ACHIEVEMENT(Recipes, "recipes_300", "Master Maker", "Know 300 recipes.", 300)
ACHIEVEMENT(Moves, "moves_5", "Quick Learner", "Learn 5 moves.", 5)
ACHIEVEMENT(Emotes, "emotes_10", "Expressive", "Learn 10 emotes.", 10)
ACHIEVEMENT(PhotoFrames, "frames_10", "Photographer", "Unlock 10 photo frames.", 10)
ACHIEVEMENT(Coins, "coins_100000", "Comfortable", "Hold 100000 Life Coins at once.", 100000)
