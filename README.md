# mod-lfg-filter

AzerothCore-modul der lader hver karakter fravælge dungeons i Dungeon Finder, også i **Random Dungeon**-køen. Random-belønningen beholdes.

## Sådan virker det

Modulet bruger AzerothCores hook `OnInitializeLockedDungeons`. En fravalgt dungeon rapporteres som "låst" for karakteren, så Dungeon Finder springer den over præcis som en dungeon man er for lav level til. Der er ingen ændringer i core.

- Fravalgte dungeons vises med en hængelås i Dungeon Finder-vinduet.
- I en gruppe gælder alle medlemmers filtre: hvis én har fravalgt en dungeon, bliver gruppen ikke sendt dertil.
- Hvis du fravælger alle dungeons i dit level-område, får du fejlen "You do not meet the requirements".

## Kommandoer (alle spillere)

| Kommando | Funktion |
|---|---|
| `.lfgfilter` | Viser dine fravalgte dungeons |
| `.lfgfilter list [wotlk\|tbc\|classic\|navn]` | Lister dungeons med ID og status (N = normal, H = heroic) |
| `.lfgfilter add <navn\|id> [heroic\|normal]` | Fravælger en dungeon (begge sværhedsgrader, medmindre du skriver `heroic` eller `normal`) |
| `.lfgfilter remove <navn\|id> [heroic\|normal]` | Tillader den igen |
| `.lfgfilter clear` | Tillader alle dungeons igen |

Eksempler:

```
.lfgfilter add oculus
.lfgfilter add culling heroic
.lfgfilter add 209
.lfgfilter list wotlk
```

Navne matcher på en del af navnet. Hvis flere dungeons passer, får du en liste og skal være mere præcis eller bruge ID'et.

Står du allerede i kø, skal du forlade køen og tilmelde dig igen, før en ændring virker.

## Client-addon (LfgFilter)

Mappen `LfgFilter` ved siden af modulet er et addon til 3.3.5a-klienten med et vindue med flueben.

- Installation: kopiér `LfgFilter` til `World of Warcraft\Interface\AddOns\`.
- Åbn vinduet med knappen **Filter** i Dungeon Finder-vinduet eller med `/lfgf`.
- Fjern fluebenet ved en dungeon (Normal/Heroic) for at fravælge den. "Vis kun dungeons til mit level" skjuler dungeons uden for dit level.

Addon'et taler med serveren via `.lfgfilter data` og `.lfgfilter set <id> <0|1>`. Svarene starter med `LFGF:` og bliver skjult i chatten.

## Installation

1. Kopiér mappen `mod-lfg-filter` til `azerothcore-wotlk/modules/`.
2. Kør CMake igen og byg serveren.
3. Kopiér `conf/mod_lfg_filter.conf.dist` til din config-mappe som `mod_lfg_filter.conf`.
4. Start worldserver. Tabellen `character_lfg_filter` oprettes automatisk i characters-databasen, hvis `Updates.EnableDatabases` inkluderer characters (standard). Ellers kør `data/sql/db-characters/*.sql` manuelt.

## Config

| Indstilling | Standard | Beskrivelse |
|---|---|---|
| `LfgFilter.Enable` | `1` | Slår modulet til/fra |
| `LfgFilter.LockStatus` | `1031` | Låse-årsagen klienten får vist i tooltip. Brug ikke `6` (det ignoreres i random-køer, når `LFG.AllowCompleted` er slået til). |
