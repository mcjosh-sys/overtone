# Adds Overtone to an Android audio_effects.xml, or takes it out again.
#
#   awk -v mode=patch -v uuid=UUID -f patch_xml.awk audio_effects.xml > out.xml
#   awk -v mode=strip -f patch_xml.awk audio_effects.xml > stock.xml
#
# patch: strips any earlier Overtone entries, then adds the library, the effect and
# an <apply> in the music <postprocess> stream (into an existing music stream, a new
# stream, or a new <postprocess> section). Lines it adds end in <!-- overtone -->,
# so strip can take exactly those out. Running patch twice gives the same file.
#
# Works line by line on the usual layout (one tag per line) and skips anything
# inside <!-- --> comments. Exits 1, printing nothing useful, if the file doesn't
# look like an effects config, so the installer can refuse to touch it.

function code_of(line,    out, i, j) {
    # The part of the line outside comments; updates in_comment across lines.
    out = ""
    while (line != "") {
        if (in_comment) {
            j = index(line, "-->")
            if (j == 0) return out
            line = substr(line, j + 3)
            in_comment = 0
        } else {
            i = index(line, "<!--")
            if (i == 0) return out line
            out = out substr(line, 1, i - 1)
            line = substr(line, i + 4)
            in_comment = 1
        }
    }
    return out
}

function ours(line, code) {
    if (index(line, MARK)) return 1
    # Older, unmarked entries (the Phase 0 harness).
    return code ~ /<(library|effect)[ \t]+name="overtone"/ || code ~ /<apply[ \t]+effect="overtone"/
}

BEGIN {
    MARK = "<!-- overtone -->"
    if (mode != "patch" && mode != "strip") { print "mode must be patch or strip" > "/dev/stderr"; exit 2 }
    if (mode == "patch" && uuid !~ /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/) {
        print "bad uuid" > "/dev/stderr"; exit 2
    }
}

{
    sub(/\r$/, "")
    raw[NR] = $0
}

END {
    if (bad) exit bad
    # Pass 1: drop our lines, note structure (outside comments only).
    n = 0
    in_comment = 0
    for (i = 1; i <= NR; i++) {
        c = code_of(raw[i])
        if (ours(raw[i], c)) continue
        line[++n] = raw[i]
        code[n] = c
    }
    # Drop music streams left empty by the strip (the harness added a whole block).
    m = 0
    for (i = 1; i <= n; i++) {
        if (code[i] ~ /<stream[ \t]+type="music"[ \t]*>/ && i < n && code[i + 1] ~ /^[ \t]*<\/stream>[ \t]*$/) {
            i++
            continue
        }
        line2[++m] = line[i]
        code2[m] = code[i]
    }
    n = m
    for (i = 1; i <= n; i++) { line[i] = line2[i]; code[i] = code2[i] }

    root = libs_end = fx_end = pp_end = music = 0
    section = ""
    for (i = 1; i <= n; i++) {
        c = code[i]
        if (c ~ /<audio_effects_conf/) root = i
        if (c ~ /<\/audio_effects_conf>/) root_end = i
        if (c ~ /<postprocess>/) section = "post"
        if (c ~ /<preprocess>/) section = "pre"
        if (c ~ /<\/postprocess>/) { if (!pp_end) pp_end = i; section = "" }
        if (c ~ /<\/preprocess>/) section = ""
        if (c ~ /<\/libraries>/ && !libs_end) libs_end = i
        if (c ~ /<\/effects>/ && !fx_end) fx_end = i
        if (section == "post" && c ~ /<stream[ \t]+type="music"[ \t]*>/ && !music) music = i
    }

    if (mode == "strip") {
        for (i = 1; i <= n; i++) print line[i]
        exit 0
    }

    if (!root || !root_end || !libs_end || !fx_end) {
        print "not an effects config (missing <audio_effects_conf>, </libraries> or </effects>)" > "/dev/stderr"
        exit 1
    }
    for (i = 1; i <= n; i++) {
        if (i == libs_end) print "        <library name=\"overtone\" path=\"libovertone.so\"/> " MARK
        if (i == fx_end) print "        <effect name=\"overtone\" library=\"overtone\" uuid=\"" uuid "\"/> " MARK
        if (!music && pp_end && i == pp_end) {
            print "        <stream type=\"music\"> " MARK
            print "            <apply effect=\"overtone\"/> " MARK
            print "        </stream> " MARK
        }
        if (!music && !pp_end && i == root_end) {
            print "    <postprocess> " MARK
            print "        <stream type=\"music\"> " MARK
            print "            <apply effect=\"overtone\"/> " MARK
            print "        </stream> " MARK
            print "    </postprocess> " MARK
        }
        print line[i]
        if (music && i == music) print "            <apply effect=\"overtone\"/> " MARK
    }
}
