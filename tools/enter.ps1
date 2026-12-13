# Dot-source from PowerShell 7. Only this process is changed.
param([switch]$Install)

$env:IDF_PATH = 'C:\esp-hfp\idf'
$env:IDF_TOOLS_PATH = 'C:\esp-hfp\tools'
$env:PYTHONUTF8 = '1'
if ($Install) {
    uv python install 3.12.16
    if ($LASTEXITCODE) { throw 'Python install failed' }
    if (!(Test-Path $env:IDF_PATH)) {
        git -c core.longpaths=true clone --depth 1 --branch v5.5.6 https://github.com/espressif/esp-idf.git $env:IDF_PATH
        if ($LASTEXITCODE) { throw 'ESP-IDF clone failed' }
    }
}
if ((git -C $env:IDF_PATH rev-parse HEAD) -ne '880a203ae603d08a94d06aa01e0d6761958e5e9e') {
    throw 'Expected ESP-IDF v5.5.6 in C:\esp-hfp\idf'
}
$env:PATH = "$(Split-Path (uv python find --managed-python 3.12.16));$env:PATH"
if ($Install) {
    git -C $env:IDF_PATH -c core.longpaths=true submodule update --init --recursive --depth 1 --jobs 6
    if ($LASTEXITCODE) { throw 'ESP-IDF submodule checkout failed' }
    & "$env:IDF_PATH\install.ps1" esp32
    if ($LASTEXITCODE) { throw 'ESP-IDF tool install failed' }
}
. "$env:IDF_PATH\export.ps1"
