# Tries the packed app on a real Windows desktop: windows.ps1 APP_FOLDER SHOTS_FOLDER
param([string]$App, [string]$Shots)
$ErrorActionPreference = 'Stop'
$shaders = Join-Path $PSScriptRoot 'shaders'
$render = Join-Path $App 'shaderpaper-render.exe'
$active = Join-Path $env:LOCALAPPDATA 'shaderpaper\active.json'
New-Item -ItemType Directory -Force $Shots | Out-Null
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$script:failed = 0

function Check($what, $ok, $detail = '') {
    if ($ok) { Write-Host "ok    $what" } else { Write-Host "FAIL  $what $detail"; $script:failed++ }
}
function Run([string[]]$arguments) {
    $out = & $render @arguments 2>&1 | Out-String
    return @{ code = $LASTEXITCODE; text = $out.Trim() }
}
# The desktop as it is on screen, icons and all.
function Shoot($name) {
    $area = [Windows.Forms.Screen]::PrimaryScreen.Bounds
    $picture = New-Object Drawing.Bitmap $area.Width, $area.Height
    $graphics = [Drawing.Graphics]::FromImage($picture)
    $graphics.CopyFromScreen($area.Location, [Drawing.Point]::Empty, $area.Size)
    $picture.Save((Join-Path $Shots "$name.png"))
    return $picture
}
# How many of a grid of points differ between two pictures, from 0 to 1.
function Differ($a, $b) {
    $changed = 0; $all = 0
    for ($x = 20; $x -lt $a.Width; $x += 40) {
        for ($y = 20; $y -lt $a.Height - 60; $y += 40) {
            $p = $a.GetPixel($x, $y); $q = $b.GetPixel($x, $y); $all++
            if ([Math]::Abs($p.R - $q.R) + [Math]::Abs($p.G - $q.G) + [Math]::Abs($p.B - $q.B) -gt 6) { $changed++ }
        }
    }
    return $changed / $all
}
function Processor { (Get-Process shaderpaper-render).TotalProcessorTime.TotalSeconds }

foreach ($name in 'simple', 'feedback', 'noise', 'raymarch') {
    $result = Run '--check', "$shaders\$name.json", '320', '180'
    Check "draws $name" ($result.code -eq 0 -and $result.text -match '"ms"') $result.text
}
$result = Run '--check', "$shaders\broken.json", '320', '180'
Check 'names the line of an error' ($result.code -eq 1 -and $result.text -match 'Image line 3: ') $result.text

(New-Object -ComObject Shell.Application).MinimizeAll()
Start-Sleep 3
$plain = Shoot 'plain'
Check 'is off at first' ((Run '--service', 'is-active').text -eq 'inactive')

# The app itself: open it and press Ctrl+Enter.
$env:OMARCHY_LOOK_SCREENSHOT = Join-Path $Shots 'app.png'
$env:OMARCHY_LOOK_KEYS = 'Ctrl+Return'
$env:OMARCHY_LOOK_DELAY_MS = '12000'
$opened = Start-Process (Join-Path $App 'shaderpaper.exe') -PassThru
Check 'the app closes by itself' ($opened.WaitForExit(60000))
$env:OMARCHY_LOOK_SCREENSHOT = $null
Check 'the app saved its window' (Test-Path (Join-Path $Shots 'app.png'))
Check 'the app started the wallpaper' ((Run '--service', 'is-active').text -eq 'active')

Start-Sleep 3
$first = Shoot 'live1'
Start-Sleep 5
$second = Shoot 'live2'
Check 'covers the desktop' ((Differ $plain $first) -gt 0.7) (Differ $plain $first)
Check 'moves' ((Differ $first $second) -gt 0.3) (Differ $first $second)

# A maximized window hides the wallpaper, so it should stop drawing.
$before = Processor; Start-Sleep 5; $busy = (Processor) - $before
$code = 'Add-Type -AssemblyName System.Windows.Forms; $f = New-Object Windows.Forms.Form; $f.WindowState = "Maximized"; $f.Add_Shown({ New-Item "$env:TEMP\sp-shown" -Force }); [Windows.Forms.Application]::Run($f)'
# Encoded, or the quotes are lost on the way.
$encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($code))
$form = Start-Process powershell -PassThru -WindowStyle Hidden -ArgumentList '-NoProfile', '-EncodedCommand', $encoded
# A slow machine takes its time to open it.
for ($i = 0; $i -lt 60 -and -not (Test-Path "$env:TEMP\sp-shown"); $i++) { Start-Sleep 1 }
Check 'the maximized window opened' (Test-Path "$env:TEMP\sp-shown")
Start-Sleep 3
Shoot 'covered' | Out-Null
$before = Processor; Start-Sleep 5; $idle = (Processor) - $before
Check 'pauses under a maximized window' ($idle -lt $busy / 4) "($busy s drawing, $idle s covered)"
Stop-Process $form
Start-Sleep 2
$before = Processor; Start-Sleep 5; $again = (Processor) - $before
Check 'goes on afterwards' ($again -gt $busy / 3) "($again s)"

# Explorer owns the desktop, and takes the wallpaper down with it.
Stop-Process -Name explorer -Force
Start-Sleep 4
if (-not (Get-Process explorer -ErrorAction SilentlyContinue)) { Start-Process explorer }
Start-Sleep 12
(New-Object -ComObject Shell.Application).MinimizeAll()
Start-Sleep 2
$back = Shoot 'after-explorer'
Check 'comes back after Explorer restarts' ((Differ $plain $back) -gt 0.7) (Differ $plain $back)

Run '--service', 'restart', $active | Out-Null
Check 'restarts' ((Run '--service', 'is-active').text -eq 'active')
Check 'enables at login' ((Run '--service', 'enable', $active).code -eq 0 -and (Run '--service', 'is-enabled').text -eq 'enabled')
$login = (Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run').Shaderpaper
Run '--service', 'stop' | Out-Null
Start-Sleep 2
Check 'stops' ((Run '--service', 'is-active').text -eq 'inactive')
Check 'leaves the old wallpaper' ((Differ $plain (Shoot 'stopped')) -lt 0.1)
# What Windows would run at login.
cmd /c "start `"`" $login"
Start-Sleep 5
Check 'the login entry starts it' ((Run '--service', 'is-active').text -eq 'active') $login
Run '--service', 'stop' | Out-Null
Check 'disables at login' ((Run '--service', 'disable').code -eq 0 -and (Run '--service', 'is-enabled').text -eq 'disabled')

$battery = & (Join-Path $App 'shaderpaper-battery.exe') | Out-String
Check 'the battery test refuses without a battery' ($LASTEXITCODE -eq 1 -and $battery -match 'battery|charger') $battery

if ($script:failed) { Write-Host "$script:failed failed"; exit 1 }

# The last check above leaves its own exit code behind.
exit 0
