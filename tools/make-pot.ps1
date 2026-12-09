# Makes a translation template: every text wrapped in T("...") or N_("...").
#   powershell -ExecutionPolicy Bypass -File tools\make-pot.ps1                    the tracker: src\**\*.cpp -> locales\template.pot
#   powershell -ExecutionPolicy Bypass -File tools\make-pot.ps1 -Feature lobbies   a package: features\lobbies\*.lua -> features\lobbies\locales\template.pot
# Run it after changing UI texts, then update a translation with Poedit (Translation > Update from POT file)
# or msgmerge:   msgmerge --update locales\tr.po locales\template.pot
param([string]$Feature = '')

$root = Split-Path -Parent $PSScriptRoot
$lit = '"(?:[^"\\\r\n]|\\.)*"'
$pattern = "\b(?:T|N_)\(\s*((?:$lit\s*)+)\)"
$entries = New-Object System.Collections.Specialized.OrderedDictionary ([StringComparer]::Ordinal)   # case matters

if ($Feature) {
    $base = Join-Path $root "features\$Feature"
    if (-not (Test-Path (Join-Path $base 'feature.ini'))) { throw "features\$Feature\feature.ini not found" }
    $files = Get-ChildItem -Path $base -Filter *.lua -Recurse
    $out = Join-Path $base 'locales\template.pot'
    $title = "the $Feature feature of L4D2 Tracker"
    $where = "features\$Feature\locales\<code>.po"
} else {
    $files = Get-ChildItem -Path (Join-Path $root 'src') -Filter *.cpp -Recurse
    $out = Join-Path $root 'locales\template.pot'
    $title = 'L4D2 Tracker'
    $where = 'locales\<code>.po'
}

function Get-Text([string]$pieces) {
    # Joins "a" "b" into one string, keeping escapes as they are (.po files, C and Lua use the same ones).
    $out = ''
    foreach ($m in [regex]::Matches($pieces, $lit)) { $out += $m.Value.Substring(1, $m.Value.Length - 2) }
    return $out
}

foreach ($file in $files | Sort-Object FullName) {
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
[void]$sb.Append(@"
# Translation template for $title.
#
# To translate: copy this file to $where (de.po, es.po, pt-BR.po...), fill in every msgstr,
# put your language's name in X-Language-Name, then restart the tracker (or Settings > Appearance > Reload languages).
# Keep %s, %d, %lld and \n exactly as they are, in the same order. An empty msgstr shows the English text.
# Poedit (poedit.net) or any text editor that saves UTF-8 works.
msgid ""
msgstr ""
"Content-Type: text/plain; charset=UTF-8\n"
"Language: \n"
"X-Language-Name: \n"
"Last-Translator: \n"
"@ + "`n`n")
foreach ($k in $entries.Keys) {
    [void]$sb.Append("#: $($entries[$k])`n")
    if ($k -match '%') { [void]$sb.Append("#, c-format`n") }
    [void]$sb.Append("msgid `"$k`"`nmsgstr `"`"`n`n")
}
New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null
[IO.File]::WriteAllText($out, $sb.ToString().Replace("`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))
"$($entries.Count) texts -> $out"
