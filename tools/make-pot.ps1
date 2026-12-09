# Makes locales\template.pot: every text in src\**\*.cpp (features included) wrapped in T("...") or N_("...").
# Run it after changing UI texts:   powershell -ExecutionPolicy Bypass -File tools\make-pot.ps1
# Then update a translation with Poedit (Translation > Update from POT file) or msgmerge:
#   msgmerge --update locales\tr.po locales\template.pot

$root = Split-Path -Parent $PSScriptRoot
$lit = '"(?:[^"\\\r\n]|\\.)*"'
$pattern = "\b(?:T|N_)\(\s*((?:$lit\s*)+)\)"
$entries = New-Object System.Collections.Specialized.OrderedDictionary ([StringComparer]::Ordinal)   # case matters

function Get-Text([string]$pieces) {
    # Joins "a" "b" into one string, keeping C escapes as they are (the .po format uses the same ones).
    $out = ''
    foreach ($m in [regex]::Matches($pieces, $lit)) { $out += $m.Value.Substring(1, $m.Value.Length - 2) }
    return $out
}

foreach ($file in Get-ChildItem -Path (Join-Path $root 'src') -Filter *.cpp -Recurse | Sort-Object FullName) {   # features too
    $text = [IO.File]::ReadAllText($file.FullName)
    foreach ($m in [regex]::Matches($text, $pattern)) {
        $s = Get-Text $m.Groups[1].Value
        $hash = $s.IndexOf('##')
        if ($hash -ge 0) { $s = $s.Substring(0, $hash) }   # "Label##id": only the label is translated
        if ($s -notmatch '[A-Za-z]') { continue }
        $line = ($text.Substring(0, $m.Index) -split "`n").Count
        $ref = $file.FullName.Substring($root.Length + 1).Replace('\', '/') + ":$line"
        if ($entries.Contains($s)) { $entries[$s] += " $ref" } else { $entries[$s] = $ref }
    }
}

$sb = New-Object System.Text.StringBuilder
[void]$sb.Append(@'
# L4D2 Player Tracker translation template.
#
# To translate: copy this file to locales\<code>.po (de.po, es.po, pt-BR.po...), fill in every msgstr,
# put your language's name in X-Language-Name, then Settings > Appearance > Reload languages.
# Keep %s, %d, %lld and \n exactly as they are, in the same order. An empty msgstr shows the English text.
# Poedit (poedit.net) or any text editor that saves UTF-8 works.
msgid ""
msgstr ""
"Content-Type: text/plain; charset=UTF-8\n"
"Language: \n"
"X-Language-Name: \n"
"Last-Translator: \n"
'@ + "`n`n")
foreach ($k in $entries.Keys) {
    [void]$sb.Append("#: $($entries[$k])`n")
    if ($k -match '%') { [void]$sb.Append("#, c-format`n") }
    [void]$sb.Append("msgid `"$k`"`nmsgstr `"`"`n`n")
}
$out = Join-Path $root 'locales\template.pot'
New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
[IO.File]::WriteAllText($out, $sb.ToString().Replace("`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))
"$($entries.Count) texts -> $out"
