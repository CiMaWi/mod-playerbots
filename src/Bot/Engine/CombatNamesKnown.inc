// The names the check lists today per class (combat-foundation CF4). Generated from tests/combat-names-known.txt (the
// offline selftest checks the two are identical); G2 empties it.
static char const* const COMBAT_NAMES_KNOWN = R"KNOWN(
# Names the combat-names check lists today, per class section and the shared section (combat-foundation CF4).
# Maintenance: written from the server's output (playerbots combat names, the ' <- referrer' part stripped), never by
# hand. Lines only leave (the selftest and the in-server check fail on a stale one); only an upstream sync adds a line,
# for a class file or an instance script, never for a base file. A new kind of entry seeds its lines once, in the
# step that adds it (CF17f: action-spell).
# action-spell: actions whose constructor name is by design no spell (they pick their spell, or cast none).
druid action-spell:cancel aquatic form
druid action-spell:cancel bear form
druid action-spell:cancel cat form
druid action-spell:cancel dire bear form
druid action-spell:cancel moonkin form
druid action-spell:cancel travel form
druid action-spell:cancel tree form
druid action-spell:caster form
paladin action-spell:cast blessing
# shared: names every class's general set holds. The two Uld names are WD's and WPE's.
shared action:thorim fall from floor action
shared trigger:yogg-saron shadow resistance trigger
)KNOWN";
