# DCS-TouchyVR: the one script for everything. Run it in a normal (non-admin) PowerShell with DCS closed.
#   TouchyVR.cmd (double-click) or .\TouchyVR.ps1     menu
#   .\TouchyVR.ps1 -Install                           install or update, features stay as they are
#   .\TouchyVR.ps1 -On touch,hud -Off picture         install or update and switch features
#   .\TouchyVR.ps1 -Sharpening Off | On               take sharpening out of the picture, or put your values back
#   .\TouchyVR.ps1 -Status | -Uninstall
# Features: touch, touchtest, hud, picture, slim, slim2k, perf, flat, radiopanel
param([switch]$Install, [string[]]$On, [string[]]$Off, [ValidateSet('On', 'Off')][string]$Sharpening, [switch]$Status, [switch]$Uninstall,
      [string]$SavedGames = "$env:USERPROFILE\Saved Games\DCS",
      [string]$DcsRoot,
      [string]$RegKey = 'HKCU:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit')
$ErrorActionPreference = 'Stop'
# with another -SavedGames (a trial run), DCS's own folder is touched only if -DcsRoot is given too
if (-not $DcsRoot -and -not $PSBoundParameters.ContainsKey('SavedGames')) { $DcsRoot = (Get-ItemProperty 'HKCU:\Software\Eagle Dynamics\DCS World' -EA SilentlyContinue).Path }
$features = [ordered]@{
    touch      = 'Cockpit touch with bare hands (A-10C II, F/A-18C, F-16C, JF-17)'
    hud        = 'Thin greenish cyan HUD and helmet lines in VR'
    picture    = 'Picture filter: clarity, sharpness, softer highlights'
    slim       = 'Texture shrinker: halves 4K textures, saves video memory'
    flat       = 'HUD colours on a flat screen (adds dxgi.dll beside DCS.exe)'
    perf       = 'Performance recording'
    touchtest  = 'Touch alignment test: marks controls, presses nothing'
    slim2k     = 'Texture shrinker for 2K textures as well'
    radiopanel = 'Radio menu line in a DCS script (only if the README tells you to)'
}
$dir     = Join-Path $SavedGames 'Scripts\GazeRadio'
$ini     = Join-Path $dir 'gazeradio.ini'
$hook    = Join-Path $SavedGames 'Scripts\Hooks\GazeRadio-hook.lua'
$json    = Join-Path $dir 'XR_APILAYER_NOVENDOR_gazeradio.json'
$options = Join-Path $SavedGames 'Config\options.lua'
$kept    = Join-Path $dir 'sharpening.txt'
$panel   = if ($DcsRoot) { Join-Path $DcsRoot 'Scripts\UI\RadioCommandDialogPanel\RadioCommandDialogsPanel.lua' }
$mark    = '--GazeRadio'
$line    = 'do local ok, e = base.pcall(function() base.dofile(base.lfs.writedir()..[[Scripts\GazeRadio\bridge.lua]]).attach(self) end) if not ok then base.print([[GazeRadio: ]]..base.tostring(e)) end end ' + $mark
$enc   = [Text.Encoding]::GetEncoding(28591) # byte-preserving

$export     = Join-Path $SavedGames 'Scripts\Export.lua'
$exportMark = '--GazeRadioCDU'
$exportLine = 'pcall(function() local l=require([[lfs]]); dofile(l.writedir()..[[Scripts\GazeRadio\cdu.lua]]).install() end) ' + $exportMark

# Export.lua without our lines (CDU and the earlier probe); everything else byte for byte
function Get-CleanExport {
    if (-not (Test-Path $export)) { return '' }
    [regex]::Replace([IO.File]::ReadAllText($export, $enc), '(\r?\n)?[^\r\n]*--GazeRadio(CDU|Probe)[^\r\n]*', '')
}
function Remove-Probe {
    Remove-Item (Join-Path $SavedGames 'Scripts\Hooks\GazeRadio-probe-hook.lua'), "$dir\probe.lua" -EA SilentlyContinue
    if (Test-Path "$dir\gazeradio.ini") {
        $t = [IO.File]::ReadAllText("$dir\gazeradio.ini", $enc)
        $n = [regex]::Replace($t, '\r?\n\[probe\]\r?\nenabled=\d', '')
        if ($n -ne $t) { [IO.File]::WriteAllText("$dir\gazeradio.ini", $n, $enc) }
    }
}

function Remove-PanelLine {
    if (-not $panel -or -not (Test-Path $panel)) { return }
    $t = [IO.File]::ReadAllText($panel, $enc)
    $n = [regex]::Replace($t, '(\r?\n)?[^\r\n]*' + [regex]::Escape($mark) + '[^\r\n]*', '')
    if ($n -ne $t) { [IO.File]::WriteAllText($panel, $n, $enc); "Removed the line from $panel" }
}
function Read-Text($f) { if (Test-Path $f) { [IO.File]::ReadAllText($f, $enc) } else { '' } }
function Get-IniValue($section, $key) {
    $m = [regex]::Match((Read-Text $ini), "(?m)^\[$section\][^\[]*?^$key=([^\r\n]*)")
    if ($m.Success) { $m.Groups[1].Value.Trim() } else { '' }
}
function Set-IniValue($section, $key, $value) {
    $r = [regex]"(?m)(?<=^\[$section\][^\[]*?^$key=)[^\r\n]*"
    $t = Read-Text $ini
    if ($r.IsMatch($t)) { [IO.File]::WriteAllText($ini, $r.Replace($t, [string]$value, 1), $enc) }
}
function Test-DcsClosed { if (Get-Process DCS -EA SilentlyContinue) { throw 'Close DCS first.' } }
function Test-Installed { (Test-Path "$dir\gazeradio.dll") -and (Test-Path $json) }

# ---- flat screen: one added file, dxgi.dll, beside DCS.exe ----
function Test-Ours($f) { [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($f)).Contains('GazeRadioFlat') }
function Get-FlatFolders { if ($DcsRoot) { 'bin', 'bin-mt' | % { Join-Path $DcsRoot $_ } | ? { Test-Path "$_\DCS.exe" } } }
function Test-Flat { [bool](Get-FlatFolders | ? { (Test-Path "$_\dxgi.dll") -and (Test-Ours "$_\dxgi.dll") }) }
function Add-Flat {
    $new = "$PSScriptRoot\dist\flat\dxgi.dll"
    if (-not (Test-Path $new)) { throw "Not found: $new. Download the release zip, or run build.cmd." }
    $at = @(Get-FlatFolders)
    if (-not $at) { throw 'DCS.exe was not found. Add -DcsRoot and the DCS World folder.' }
    foreach ($d in $at) { if ((Test-Path "$d\dxgi.dll") -and -not (Test-Ours "$d\dxgi.dll")) { throw "$d\dxgi.dll belongs to something else (ReShade?). It was left alone." } }
    foreach ($d in $at) { Copy-Item $new "$d\dxgi.dll" -Force; Unblock-File "$d\dxgi.dll"; "Added $d\dxgi.dll" }
}
function Remove-Flat {
    foreach ($d in @(Get-FlatFolders)) {
        $f = "$d\dxgi.dll"
        if (-not (Test-Path $f)) { continue }
        if (Test-Ours $f) { Remove-Item $f; "Removed $f" } else { "Left alone, not from here: $f" }
    }
}

# ---- features ----
function Get-Features {
    $s = @{}; foreach ($k in $features.Keys) { $s[$k] = $false }
    if (Test-Installed) {
        $s.touch = (Get-IniValue touch enabled) -eq '1'; $s.touchtest = (Get-IniValue touch test) -eq '1'
        $s.hud = (Get-IniValue hud enabled) -eq '1'; $s.picture = (Get-IniValue picture enabled) -eq '1'
        $s.perf = (Get-IniValue perf enabled) -eq '1'; $s.slim = (Get-IniValue slim level) -match '^[12]$'; $s.slim2k = (Get-IniValue slim level) -eq '2'
    }
    $s.flat = Test-Flat
    $s.radiopanel = [bool]($panel -and (Read-Text $panel).Contains($mark))
    $s
}
function Set-Features([string[]]$turnOn, [string[]]$turnOff) {
    $s = Get-Features
    foreach ($k in $turnOn) {
        $s[$k] = $true
        if ($k -eq 'touch') { $s.touchtest = $false } elseif ($k -eq 'touchtest') { $s.touch = $false } elseif ($k -eq 'slim2k') { $s.slim = $true }
    }
    foreach ($k in $turnOff) { $s[$k] = $false; if ($k -eq 'slim') { $s.slim2k = $false } }
    Install-Layer $s
    if ($s.flat) { Add-Flat } elseif ($turnOff -contains 'flat') { Remove-Flat }
    if ($turnOn -contains 'radiopanel') {
        if (-not $panel -or -not (Test-Path $panel)) { throw "Radio panel script not found under '$DcsRoot'" }
        Remove-PanelLine
        Copy-Item $panel "$dir\RadioCommandDialogsPanel.lua.orig" -Force
        [IO.File]::AppendAllText($panel, "$([char]13)$([char]10)$line", $enc)
        "Added the bridge line to $panel"
    } elseif ($turnOff -contains 'radiopanel') { Remove-PanelLine }
}
# ---- texture shrinker: every installed aircraft's cockpit stays sharp ----
function Add-KeepSharp { # adds what is found to the list that comes with the toolkit
    $own = if ($DcsRoot) { Join-Path $DcsRoot 'Mods\aircraft' }; $added = Join-Path $SavedGames 'Mods\aircraft'
    try {
        if (-not ('KeepSharp' -as [type])) { Add-Type -Path "$PSScriptRoot\tools\KeepSharp.cs" -ReferencedAssemblies System.Core, System.IO.Compression, System.IO.Compression.FileSystem }
        Write-Host 'Looking for the cockpit textures of your aircraft. The first time this can take a minute or two.'
        $found = [KeepSharp]::Scan([string[]]@($own | ? { $_ }), [string[]]@($added), (Join-Path $SavedGames 'Liveries'), "$dir\keep_scan.txt")
        if ($found.Count) { Add-Content "$dir\keep_sharp.txt" $found -Encoding ascii }
        $m = @([KeepSharp]::Modules); $with = @($m | ? { $_.Textures })
        if ($with) { "The texture shrinker leaves the cockpits of these aircraft modules sharp: $(($with | % Name) -join ', ')." }
        $none = @($m | ? { -not $_.Textures } | % Name); if ($none) { "No large cockpit textures found in: $($none -join ', ')." }
        if (-not $m) { 'No aircraft modules found, so only the cockpits on the list that comes with the toolkit stay sharp.' }
    } catch { Write-Warning "The aircraft could not be searched ($($_.Exception.Message)). Only the cockpits on the list that comes with the toolkit stay sharp." }
}
function Install-Layer($s) {
    if (-not (Test-Path $SavedGames)) { throw "Not found: $SavedGames. Start DCS once, or add -SavedGames and the folder." }
    if (-not (Test-Path "$PSScriptRoot\dist\gazeradio.dll")) { throw "Not found: $PSScriptRoot\dist\gazeradio.dll. Download the release zip, or run build.cmd." }
    $Touch = $s.touch; $TouchTest = $s.touchtest; $Perf = $s.perf; $Hud = $s.hud; $Picture = $s.picture; $Slim = [int]$s.slim + [int]$s.slim2k
    New-Item $dir, (Split-Path $hook) -ItemType Directory -Force | Out-Null
    Copy-Item "$PSScriptRoot\dist\gazeradio.dll", "$PSScriptRoot\lua\bridge.lua", "$PSScriptRoot\lua\cdu.lua", "$PSScriptRoot\lua\cdu_layout.lua", "$PSScriptRoot\lua\touch_map.lua", "$PSScriptRoot\lua\touch_map_f18.lua", "$PSScriptRoot\lua\touch_map_f16.lua", "$PSScriptRoot\lua\touch_map_jf17.lua", "$PSScriptRoot\layer\keep_sharp.txt" $dir -Force
    Unblock-File "$dir\gazeradio.dll"
    if (-not (Test-Path $ini)) { Copy-Item "$PSScriptRoot\layer\gazeradio.ini" $dir }
    Copy-Item "$PSScriptRoot\lua\GazeRadio-hook.lua" $hook -Force
    @{ file_format_version = '1.0.0'; api_layer = @{
        name = 'XR_APILAYER_NOVENDOR_gazeradio'; library_path = '.\gazeradio.dll'; api_version = '1.0'
        implementation_version = '1'; description = 'Gaze-operated DCS radio menu and hand-tracked CDU'
        disable_environment = 'DISABLE_GAZERADIO' } } | ConvertTo-Json | Set-Content $json -Encoding ascii
    if (-not (Test-Path $RegKey)) { New-Item $RegKey -Force | Out-Null }
    New-ItemProperty $RegKey -Name $json -Value 0 -PropertyType DWord -Force | Out-Null
    Remove-Probe
    if ([IO.File]::ReadAllText("$dir\gazeradio.ini", $enc) -notmatch '(?m)^\[cdu\]') {
        $d = [IO.File]::ReadAllText("$PSScriptRoot\layer\gazeradio.ini", $enc)
        [IO.File]::AppendAllText("$dir\gazeradio.ini", "`r`n" + $d.Substring($d.IndexOf('[cdu]')), $enc)
    }
    $t = [IO.File]::ReadAllText("$dir\gazeradio.ini", $enc)
    if ($t -notmatch '(?m)^hand=') { # settings added after the first CDU version
        [IO.File]::WriteAllText("$dir\gazeradio.ini", ([regex]'(?m)^\[cdu\]').Replace($t, "[cdu]`r`nhand=1`r`nhand_opacity=0.85", 1), $enc)
    }
    $t = [IO.File]::ReadAllText("$dir\gazeradio.ini", $enc)
    $n = [regex]::Replace($t, '(\r?\n)*\[touch\]\r?\n(test|enabled)=\d(?=\r?\n|$)', '')
    if ($TouchTest) { $n = $n.TrimEnd() + "`r`n`r`n[touch]`r`ntest=1`r`n"; 'Touch alignment test is ON, nothing is pressed.' }
    elseif ($Touch) { $n = $n.TrimEnd() + "`r`n`r`n[touch]`r`nenabled=1`r`n"; 'Cockpit touch is ON.' }
    else { 'Cockpit touch is off (install with -Touch to turn it on).' }
    $n = [regex]::Replace($n, '(\r?\n)*\[perf\]\r?\nenabled=\d(?=\r?\n|$)', '')
    if ($Perf) { $n = $n.TrimEnd() + "`r`n`r`n[perf]`r`nenabled=1`r`n"; "The performance probe is ON, recording to $dir\perf." }
    $n = [regex]::Replace($n, '(\r?\n)*\[slim\]\r?\nlevel=\d(?=\r?\n|$)', '')
    if ($Slim) { $n = $n.TrimEnd() + "`r`n`r`n[slim]`r`nlevel=$Slim`r`n"; "The texture shrinker is ON, level $Slim."; Add-KeepSharp }
    if ($n -match '(?m)^color=140,245,95\r?$' -and $n -match '(?m)^width=0\.85\r?$') { # still the first version's defaults
        $n = $n.Replace('color=140,245,95', 'color=60,245,180').Replace('width=0.85', 'width=0.42').Replace('0.7 to 1.3.', '0.25 to 1.3.')
    }
    $hudOn = [regex]'(?m)(?<=^\[hud\][^\[]*^enabled=)\d'   # an existing section keeps its colour and width
    if ($hudOn.IsMatch($n)) { $n = $hudOn.Replace($n, [string][int][bool]$Hud, 1) }
    elseif ($Hud) { $n = $n.TrimEnd() + "`r`n`r`n[hud]`r`n; A-10C, F/A-18C and F-16C HUD and helmet lines. Read when DCS starts.`r`nenabled=1`r`n; Red, green, blue from 0 to 255. DCS's own is 1,255,2.`r`ncolor=60,245,180`r`n; 1 = as DCS draws them, 0.25 to 1.3.`r`nwidth=0.42`r`n; 0.3 to 2`r`nbrightness=1`r`n" }
    if ($Hud) { 'The thin greenish cyan HUD and helmet lines are ON.' }
    $picOn = [regex]'(?m)(?<=^\[picture\][^\[]*^enabled=)\d'
    if ($picOn.IsMatch($n)) { $n = $picOn.Replace($n, [string][int][bool]$Picture, 1) }
    elseif ($Picture) { $n = $n.TrimEnd() + "`r`n`r`n[picture]`r`n; Save this file while flying and the picture follows within a second (only enabled needs a restart).`r`nenabled=1`r`n; All from 0 (nothing) to 1. Contrast against the surroundings:`r`nclarity=0.35`r`n; Fine detail:`r`nsharpness=0.3`r`n; How much bright areas come down:`r`nhighlights=0.4`r`n; How much the brightest whites come down:`r`nwhites=0.3`r`n; Colour of white, -1 cooler to 1 warmer:`r`nwarmth=0`r`n; All of the above together, 0 to 2. Ctrl+Shift+Alt+PageUp and PageDown change it, Ctrl+Shift+Alt+F compares with DCS's own.`r`nstrength=1`r`n" }
    if ($Picture) { 'The picture filter is ON.' }
    if ($n -ne $t) { [IO.File]::WriteAllText("$dir\gazeradio.ini", $n, $enc) }
    $c = Get-CleanExport
    if ((Test-Path $export) -and -not (Select-String -Path $export -Pattern $exportMark -SimpleMatch -Quiet)) { Copy-Item $export "$dir\Export.lua.before-cdu" -Force }
    [IO.File]::WriteAllText($export, $c + "$([char]13)$([char]10)" + $exportLine, $enc)
    "Installed to $dir"
}

# ---- sharpening: DCS's own and the picture filter's ----
$dcsSharp = [regex]'(?m)(?<=^\s*\["Sharpening"\]\s*=\s*)[\d.]+'
function Set-Sharpening($to) {
    if (-not (Test-Installed)) { throw 'Install the toolkit first.' }
    $o = Read-Text $options; $m = $dcsSharp.Match($o)
    if ($to -eq 'Off') {
        if (-not (Test-Path $kept)) { # a second Off must not save the zeros
            "dcs=$($m.Value)", "sharpness=$(Get-IniValue picture sharpness)", "clarity=$(Get-IniValue picture clarity)" | Set-Content $kept -Encoding ascii
        }
        if ($m.Success) { [IO.File]::WriteAllText($options, $dcsSharp.Replace($o, '0', 1), $enc) }
        Set-IniValue picture sharpness 0; Set-IniValue picture clarity 0
        'Sharpening is OFF in DCS and in the picture filter. Your values are saved for -Sharpening On.'
    } else {
        if (-not (Test-Path $kept)) { 'Nothing to put back: sharpening was not switched off here.'; return }
        $v = @{}; Get-Content $kept | % { $k, $x = $_ -split '=', 2; $v[$k] = $x }
        if ($m.Success -and $v.dcs) { [IO.File]::WriteAllText($options, $dcsSharp.Replace($o, $v.dcs, 1), $enc) }
        if ($v.sharpness) { Set-IniValue picture sharpness $v.sharpness }
        if ($v.clarity) { Set-IniValue picture clarity $v.clarity }
        Remove-Item $kept
        'Your sharpening values are back.'
    }
    'Virtual Desktop has its own Sharpening setting in the headset; this script cannot reach it.'
}

function Remove-Toolkit {
    if (Test-Path $kept) { Set-Sharpening On }
    if (Test-Path $RegKey) { Remove-ItemProperty $RegKey -Name $json -EA SilentlyContinue }
    Remove-Flat
    Remove-PanelLine
    Remove-Probe
    if (Test-Path $export) {
        $c = Get-CleanExport
        if ($c -eq '') { Remove-Item $export } elseif ($c -ne [IO.File]::ReadAllText($export, $enc)) { [IO.File]::WriteAllText($export, $c, $enc) }
    }
    Remove-Item $hook -EA SilentlyContinue
    if (Test-Path $dir) { Remove-Item $dir -Recurse }
    'DCS-TouchyVR removed.'
}
function Show-Status {
    $s = Get-Features; $i = 0
    ''; if (Test-Installed) { 'DCS-TouchyVR is installed (radio menu and A-10C II CDU included).' } else { 'DCS-TouchyVR is not installed. Choosing a feature installs it.' }
    ''; foreach ($k in $features.Keys) { $i++; '  {0}  {1,-3}  {2}' -f $i, $(if ($s[$k]) { 'ON' } else { 'off' }), $features[$k] }
    '  S  {0}  Sharpening in DCS and in the picture filter' -f $(if (Test-Path $kept) { 'off' } else { 'as you set it' })
}
function Show-Menu {
    while ($true) {
        Show-Status | Out-Host
        '', '  I  Install or update     U  Uninstall     Q  Quit', '' | Out-Host
        $a = Read-Host 'Number or letter'
        if ($null -eq $a -or $a -eq 'q') { return }
        try {
            if ($a -match '^[1-9]$') { Test-DcsClosed; $k = @($features.Keys)[[int]$a - 1]; if ((Get-Features)[$k]) { Set-Features @() @($k) | Out-Host } else { Set-Features @($k) @() | Out-Host } }
            elseif ($a -eq 'i') { Test-DcsClosed; Set-Features @() @() | Out-Host }
            elseif ($a -eq 's') { Test-DcsClosed; Set-Sharpening $(if (Test-Path $kept) { 'On' } else { 'Off' }) | Out-Host }
            elseif ($a -eq 'u') { Test-DcsClosed; if ((Read-Host 'This also deletes your settings and recordings. Type YES to go on') -ceq 'YES') { Remove-Toolkit | Out-Host } }
        } catch { Write-Host $_.Exception.Message -ForegroundColor Yellow }
    }
}

# "a,b" arrives as one string when started with powershell -File
$On  = @($On  | % { "$_" -split ',' } | % { $_.Trim().ToLower() } | ? { $_ })
$Off = @($Off | % { "$_" -split ',' } | % { $_.Trim().ToLower() } | ? { $_ })
foreach ($k in $On + $Off) { if ($k -notin $features.Keys) { throw "Unknown feature '$k'. Known: $($features.Keys -join ', ')" } }
if ($Status) { Show-Status; return }
if (-not ($Install -or $On -or $Off -or $Sharpening -or $Uninstall)) { Show-Menu; return }
Test-DcsClosed
if ($Uninstall) { Remove-Toolkit; return }
if ($Install -or $On -or $Off) { Set-Features $On $Off }
if ($Sharpening) { Set-Sharpening $Sharpening }
