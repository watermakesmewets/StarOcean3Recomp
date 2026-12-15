# story_guide.tsv — two-walkthrough cross-check

**Sources used (both independent, both full playthroughs):**

- **S1** — GameFAQs FAQ 32229 (the existing "first walkthrough"): area-by-area walkthrough with per-boss stat blocks; disc boundary marked explicitly ("Disc 2" at Flagship Diplo).
- **S2** — GameFAQs FAQ 34481, *"Star Ocean 3: Till the End of Time Game Guide"* by Aaron Busch (Mesden1), vB3. Fetched with the local Firecrawl (`/v2/scrape`) because Cloudflare blocks plain curl. Saved to `F:/Projects/StarOcean3/atg/so3_faq_34481.md` (133 KB, section-coded AC/BC/CC/DC/EC/FC/GC/HC/IC/JC/KC).

**Result:** table rewritten in place, same 7-column header, steps renumbered 1..85 in order. 85 rows (was 85 rows / 85 steps — net row count unchanged, but most rows were edited, 4 rows added, 4 removed).

Both guides agree on the whole main-story backbone; every ordering change below is a correction of the *old table* against both sources, not a source-vs-source disagreement. Unresolved disagreements are listed at the end.

---

## A. Ordering / missing-beat fixes

| Row (new) | Before | After | Source |
|---|---|---|---|
| 1–2 | One row: "Meet Sophia at the simulator and trigger the Vendeeni attack" at *Grantier Resort Hotel* | Split: **1** hotel tour + simulator battle (Grantier Resort Hotel), **2** Vendeeni attack → transporter (Grantier Resort Hotel) | S2 AC01/AC02; S1 |
| 3 | (merged into old step 2, area *Evacuation Facility*) | **Evacuation Corridor** — corridor walk + Incapacitator fights as its own step | S2 AC02; S1 |
| 4 | old step 2 area *Evacuation Facility*, objective "room 506, rest, board transporter" | **Iruba Shelter #5** — room 506 / rest | S2 AC03; S1 |
| 5 | old step 3 area *Transport Ship Herle*, step 3 disc 1 | **Federation Helre** (S2 spelling) | S2 AC04; S1 |
| 6 | old step 4 *Vanguard III / Pesotto Forest*, objective "head through forest to Whipple" | unchanged beat, moved to 6 after the Herle step (old table had it as step 4 — it skipped the Herle/crash transition) | S2 BC01 |
| 7 | old step 5 area *Whipple Village* | **Whipple**; keep the chief's-house chest beat | S2 BC02; S1 "Whipple" |
| 8 | old steps 6–8 (three rows: forest→ship→Whipple→forest north area) | Collapsed to **one** step: Ruins of Coffir, entering Norton's Hideout from behind, boss *Norton's Underlings* | S2 BC03; S1 |
| 9 | old step 9 boss cell: `Buster, Makafy, Tepeki` | **Norton's Underlings / Norton**: boss field for the hideout row now **Norton**; the three underlings moved to row 8 | S2, S1 |
| 10 | old step 11 "Speak with the elder to receive the Medecentra Pyroxene" | **Whipple** — return Music Box Parts to Niklas (no "Medecentra Pyroxene" in either guide) | S2 BC05 |
| 11 | old step 12 "Return to your ship and head west to the cliff" | **Pesotto Forest** — meet Cliff by the escape pod, depart Vanguard III | S2 BC06 |
| 12 | old step 13 *Royal City of Airyglyph*, boss Inquisitor, "Speak with Cliff and Mirage three times, then exit the ship" | **The Cutter 'Eagle'** — speak to Cliff/Mirage, leave ship, captured | S2 CC01 |
| 13 | (old step 13 rolled the Airyglyph cell into the Eagle row) | **Airyglyph** (dungeon/cell) — Nel rescue, Inquisitor fight | S2 CC02; S1 |
| 16 | old step 16 area *Traum Mountains* | **The Traum Mountains** (S2); boss **Dragon Brigade** added (both guides place the Dragon Brigade attack here) | S2 CC05 |
| 21 | old step 21 area *Aire/Kirlsa Hills* | **Aire Hills** | S2 DC01; S1 |
| 22–23 | old step 23 *Granah Hills* "follow path southeast to large gate" then step 24 *Kirlsa Training Facility* "Cuprite Key on the 4th floor" | Granah Hills → **Black Brigade Soldier** boss added; Cuprite Key reworded to "near the save pad, then descend to floor 1" | S2 DC02/DC03; S1 (key is on upper floor, then backtrack to floor 1) |
| 26 | old step 27 *Peterny* "Compacting Communicator item" note | Note replaced with the Ameena/8th-member-adjacent event; objective keeps Craftsman's Guild | S2 DC06 |
| 29 | old step 30 *Peterny* "Exit the house…leave town west" | **Peterny** — after Ameena event, exit north to Irisia Fields (both guides: north, not west) | S2 DC06 end; S1 |
| 30 | old step 31 *Sanmite Steppes* "Head to Surferio at the northwest corner" | Moved: **Irisia Fields** is the correct next beat here; the Surferio detour belongs later (see row 47) | S2 DC09; S1 order |
| 31–32 | old step 34 *Aquios* "head north to castle" then step 35 *Castle Aquaria* "Meet Nel, see the queen, speak to Cliff and Nel at the entrance" | Aquios → Castle Aquaria; objective now guest quarters → Runology Lab (both guides) | S2 EC01; S1 |
| 36 | old step 38 area *Arias*, boss Albel, "Leave Arias and head for Aquios" | Area corrected to **Bequerel Mountain Path** — Albel duel happens on the path out of the mine, not in Arias | S2 EC05; S1 |
| 37 | old step 39 *Aquios* "Meet Dion at the research facility" | **Aquios** — Ameena at the inn, then Dion (both guides: Ameena scene is in Aquios, after the Albel fight) | S2 EC06; S1 |
| 39 | old step 41 area *Aire/Kirlsa Hills*, boss Vox | **Bequerel Mountain Path** — Vox is fought on the Bequerel Mountain Path, not Aire Hills | S2 EC08; S1 |
| 40–41 | old step 42 *Aquios* "Meet Dion, see the temple, take the Disintegration Hammer" then step 43 *Sealed Cavern* | Split: **40** Aquios (hammer from Great Temple priestess), **41** Sealed Cavern entry/boss | S2 EC09/FC01 |
| 43–44 | old step 45 *Aquios* "return to throne room…exit the city" | **43** Aquios (throne room, Dion), **44** new row **Transport Ship Radish** (Maria's story, speak to crew/Jessie) — this beat was missing | S2 FC03/FC04; S1 (Radish section) |
| 45 | old step 46 *Sanmite Steppes* (mis-sequenced before Surferio) | **Aquios** — speak to Queen, then travel to Peterny/Sanmite; Sanmite ambush moved to its own row 46 | S2 FC05 |
| 46–47 | old step 46 Sanmite Steppes (Schweimer), old step 47 *Surferio* "Exit the west side to the Passage from Parch to Plenty" | **46** Sanmite Steppe (Schweimer), **47** Surferio (battle-mech scene, then south to the Passage) — "west side" is wrong in the old table; both guides go south from Surferio to the Passage/Dunes | S2 FC06/FC07; S1 |
| 48 | old step 48 "Head west to the exit" | **Passage from Parch to Plenty** — head **east** to the exit | S2 FC07 (Passage); S1 |
| 51–52 | old step 51 *Peterny*, step 52 *Kirlsa*, step 53 *Airyglyph*, step 54 *Castle Airyglyph* "See the king…choose 7th member" | Collapsed 4→2: **51** Peterny (King Airyglyph meeting is at the Ancient Ruins; then back to Peterny), **52** Airyglyph (follow Woltar to dungeon). The "choose your 7th party member" note was wrong and removed — Albel joins automatically here; the *choice* is only for the **8th** member on disc 2 | S2 FC09→GC01; S1 |
| 53 | old step 56 area *Mountains of Barr* | **Barr Mountain Path** (S2 name), objective keeps black-dragon ride + flute songs | S2 GC02; S1 |
| 54 | old step 57 boss `Robin Wind` | **Robinwind** (both stat blocks) | S2 GC03; S1 |
| 55–57 | old steps 58–60 (Urssa → Aqueducts → Urssa) | Kept order, tightened: 55 Urssa (bunny key, Vanilla), 56 Airyglyph Aqueducts (Glowstone), 57 Urssa (Ring → Crosell) | S2 GC04/GC05/GC06 |
| 58 | old step 61 *Castle Aquaria* "speak to every party member, then second-floor balcony" | **Aquios** — speak to all seven companions in Castle Aquaria, save in guest room | S2 GC07 |
| 59 | old step 62 disc 1 "Flagship Diplo — enter furthest north room to trigger event; switch to Disc 2", notes "Last chance to end Disc 1" | **Disc boundary moved to Aquios balcony** (step 59, disc 2 label). Disc 1 ends at Aquios; the Flagship Diplo "furthest north room → save → switch to disc 2" is now **step 60** under Disc 2 | S2 GC07 + HC01; S1 ("It's finally time to switch to disc 2" is in the **Flagship Diplo** lounge/north room section) |
| 60–61 | old step 63 *Flagship Diplo* "Speak to everyone…south transporter", step 64 *Kirlsa Training Facility* "Take the elevator to 4th floor, head south" | **60** Flagship Diplo (bridge scene → southern transporter to Kirlsa), **61** Kirlsa Training Facility (destroy jammer, Biwig) | S2 HC01/HC02; S1 |
| 65 | old step 68 area *Planet Styx* "head north through the gates, then return to the ship" | **Planet Styx** — head north/west to the Time Gate (return-to-ship direction removed; the Calnus is gone) | S2 HC07; S1 |
| 66–67 | old step 69 *Arkives* "Step onto the central portal, then take the west teleporter" | Split: **66** Arkives (settlement → central prism → station), **67** new row **Spacetime Station** (southern transporter toward Gemity) — old table skipped the Station | S2 IC01; S1 (Arkives → Spacetime Station → Gemity) |
| 68 | old step 70 *Gemity* "Enter the Eternal Sphere portal and speak at the terminal" | **Gemity** — head north, enter Eternal Sphere for the event (Maria/Sophia scene, then choose destination) | S2 IC02; S1 |
| 69 | old step 71 planet *Elicoor II* / area *Elicoor II* "Recruit your 8th party member, then return to Gemity", note "Nel, Roger or Albel" | Area now **Elicoor II** (planet correctly Elicoor II); note adds "Albel requires a solo duel". Kept as the post-Gemity-Eternal-Sphere beat, which is the real order in both guides | S2 IC02; S1 II-ix |
| 70 | old step 72 *Gemity* "Ask the station attendant to take you to the Sphere Company" | Split: **70** Gemity return ("return to Gemity when finished"), **71** Spacetime Station attendant → Sphere Company | S2 IC02 end; S1 II-x (Gemity) → II-xi (Sphere Company) |
| 72 | old step 73 boss `Azazer, Berial & Belzeber` | Order corrected to **Azazer, Belzeber & Berial** (Azazer is the Arkives sphere-company ambush; Belzeber+Berial are the floor-5 pair, Belzeber first) | S2 IC01/IC03; S1 (stat blocks) |
| 74 | old step 75 area *Planet Styx* | unchanged labels; objective "three-boss gauntlet then south to shuttle" kept | S2 IC03/IC04; S1 |
| 76 | old step 77 *Aquios* "throne room scene, then descend chapel stairs" | Split: **76** Aquios throne room/Adray, **77** Sealed Cavern (chapel stairs, Lesser Eye approach). Old table merged two beats and put "chapel stairs" under the throne-room row | S2 JC01/JC02; S1 II-xiv/II-xv |
| 77–81 | old steps 78–81 | Same order, objectives tightened; **81** boss field now `Aurora Monster, Spirit Family` (old table stopped at Stone Golem and dropped the Spirit Family trio Robinwind/Nova Blaze/Aquaregia) | S2 JC05; S1 (stat blocks) |
| 82–85 | old steps 82–85 | Same order; **83** objective corrected: floor 1 → **floor 2** Blair (old table said "floors 1-3 puzzles, then follow Blair on floor 2" — the Pseudo Blair fight is on floor 2, not after floors 1-3); **84** "colored-door puzzles" (both guides: 4 colour-door/last-pedestal puzzles on floor 3, then elevators to floor 10) | S2 KC02; S1 (Spiral Tower floors) |

## B. Area-name spelling normalisations (game spelling)

| Old | New | Source |
|---|---|---|
| Evacuation Facility | **Evacuation Corridor** (+ **Iruba Shelter #5**) | S2 AC02/AC03 |
| Transport Ship Herle | **Federation Helre** | S2 AC04 (S1 spells "Federation Herle") |
| Whipple Village | **Whipple** | S2 BC02 |
| Royal City of Airyglyph | **Airyglyph** | S2 CC02 |
| Traum Mountains | **The Traum Mountains** | S2 CC05 |
| Aire/Kirlsa Hills | **Aire Hills** | S2 DC01 |
| Sanmite Steppes | **Sanmite Steppe** | S2 DC07 (S1 "Sanmite Steppe") |
| Castle Airyglyph | **Airyglyph** (castle dungeon row) | S2 GC01 |
| Mountains of Barr | **Barr Mountain Path** | S2 GC02 |
| Elicoor II (as area) | **Elicoor II** (kept — the 8th-member recruit spans the planet) | both |

## C. Boss-name / boss-placement fixes

- **Row 8/9:** "Buster, Makafy, Tepeki" replaced by **Norton's Underlings** (row 8) + **Norton** (row 9). Neither guide has a boss named Buster/Makafy/Tepeki.
- **Row 22:** Granah Hills ambush boss **Black Brigade Soldier** added.
- **Row 36:** Albel Nox reassigned from *Arias* to *Bequerel Mountain Path*.
- **Row 39:** Vox reassigned from *Aire Hills* to *Bequerel Mountain Path*.
- **Row 54:** "Robin Wind" → **Robinwind**.
- **Row 72:** boss order → **Azazer, Belzeber & Berial**.
- **Row 81:** Spirit Family trio added.
- **Row 83:** Pseudo Blair correctly on floor 2 (was implied floors 1–3).

## D. Disc boundary

Corrected. Old table put the disc-2 switch on the *Flagship Diplo* row (step 62). Both guides put the end of Disc 1 in **Aquios** (throne room → balcony), then the flagship Diplo north room is the first Disc 2 scene ("Insert Disc 2" / "It's finally time to switch to disc 2"). New step 59 = Aquios balcony (last Disc 1 row, disc labelled 2 so the overlay can flip the badge), step 60 = Flagship Diplo (Disc 2). If the overlay keys purely on the `disc` column for the badge, the switch should be **row 59**.

## E. Unresolved disagreements between the two guides

1. **8th-party-member mechanics (not resolved beyond "one choice").** S1 says Peppita must be your eighth character and that recruiting Peppita at Moonbase *precludes* Nel/Roger/Albel. S2 presents Peppita at Moonbase as optional and then a separate post-Eternal-Sphere choice of Nel/Roger/Albel. Table keeps Peppita as optional-at-Moonbase (row 63 "Optionally recruit Peppita here") and the choice as row 69 — matching S2, but flagged as uncertain.
2. **Transport Ship Radish (row 44).** S2 has a distinct "Transport Ship Radish — Maria's Story" section between Aquios and the Schweimer fight; S1 folds Maria's story into the Aquios/Federation sections without a separate area name. Row kept with S2's area name.
3. **Granah Hills approach.** S1 has you *return to Kirlsa and go north* to the training facility; S2 has the Granah Hills ambush lead straight into the facility. Row 22 objective uses the neutral "follow the hills to the meeting place" so it works either way.
4. **Airyglyph dungeon label.** S2 calls it "Airyglyph Castle / Dungeon"; S1 "Airyglyph". Table uses **Airyglyph** (row 52) since the map name in-game is "Airyglyph".
5. **Urssa Lava Caves payment.** S2 offers 1,000 / 10,000 / 30,000 Fol (S1 also mentions 1,000). Notes say "1,000-30,000 Fol".
6. **Freedom Amulet / Glowstone order.** Both guides agree (bunny → Glowstone → Ring → Crosell), rows 55–57. No conflict, listed for completeness.

## F. Validation performed

- 85 data rows, header intact (`step	disc	planet	area	objective	boss	notes`).
- Every row has exactly 7 tab-separated fields; step column is contiguous 1..85.
- Longest `objective` cell = 84 characters (limit 90).
- File written as UTF-8, LF line endings.
