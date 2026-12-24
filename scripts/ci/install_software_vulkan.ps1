# CI only: gives a Windows runner, which has no GPU, a Vulkan driver that draws on the CPU (Mesa's Lavapipe), so the
# tests that draw run there too.
#
# The Vulkan loader ignores VK_DRIVER_FILES and VK_LAYER_PATH in an elevated process, and a runner's processes are
# elevated. So the driver and the validation layer are registered in the registry, like an installer does.
#
# usage: install_software_vulkan.ps1 -ValidationLayer <path of VkLayer_khronos_validation.json; may be built later>
param(
    [Parameter(Mandatory = $true)][string]$ValidationLayer
)
$ErrorActionPreference = 'Stop'

function Get-Archive([string]$Url, [string]$Sha256, [string]$Destination) {
    $file = "$Destination.archive"
    curl.exe -fsSL --retry 3 -o $file $Url
    if ($LASTEXITCODE) { throw "download failed: $Url" }
    $actual = (Get-FileHash $file -Algorithm SHA256).Hash
    if ($actual -ne $Sha256) { throw "$Url has SHA256 $actual, expected $Sha256" }
    7z x $file "-o$Destination" -y | Out-Null
    if ($LASTEXITCODE) { throw "unpacking failed: $file" }
}

function Register-Manifest([string]$Kind, [string]$Manifest) {
    $key = "HKLM:\SOFTWARE\Khronos\Vulkan\$Kind"
    New-Item -Path $key -Force | Out-Null
    New-ItemProperty -Path $key -Name $Manifest -Value 0 -PropertyType DWord -Force | Out-Null
}

$root = Join-Path $env:RUNNER_TEMP 'software-vulkan'
New-Item -ItemType Directory -Force $root | Out-Null
Get-Archive 'https://github.com/pal1000/mesa-dist-win/releases/download/26.2.4/mesa3d-26.2.4-release-msvc.7z' `
    '351FC8C8B695878FFB3EAA044B3EAD08672A48B1A045E3C3E3975811DF0F6695' "$root\mesa"
Get-Archive 'https://sdk.lunarg.com/sdk/download/1.4.370.0/windows/vulkan-runtime-components.zip' `
    'C6DA9E9A9CD77302E93FA4D1C5E1BBE7587ABAD80108D5DBEBEBE0D9EE9DD82F' "$root\runtime"

$driver = Get-ChildItem "$root\mesa\x64" -Filter 'lvp_icd*.json' | Select-Object -First 1
if (-not $driver) { throw 'the Mesa package has no Lavapipe driver' }
Register-Manifest 'Drivers' $driver.FullName
Register-Manifest 'ExplicitLayers' $ValidationLayer

$runtime = Get-ChildItem "$root\runtime" -Recurse -Directory -Filter x64 | Select-Object -First 1
Copy-Item "$($runtime.FullName)\vulkan-1.dll" "$env:WINDIR\System32\vulkan-1.dll" -Force
& "$($runtime.FullName)\vulkaninfo.exe" --summary
if ($LASTEXITCODE) { throw 'the software Vulkan driver does not start' }
