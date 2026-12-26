param([switch]$BuildOnly, [switch]$Amoled216)
$ErrorActionPreference = 'Stop'
$dir = Join-Path $PSScriptRoot '..\build\desktop'
New-Item -ItemType Directory -Force $dir | Out-Null
Push-Location $dir
try {
    if (!(Test-Path 'lvgl\.git')) {
        git clone --depth 1 --filter=blob:none --sparse --branch v9.5.0 https://github.com/lvgl/lvgl.git lvgl
        if ($LASTEXITCODE) { throw 'LVGL download failed' }
    }
    if ((git -C lvgl rev-parse HEAD) -ne '85aa60d18b3d5e5588d7b247abf90198f07c8a63') {
        throw 'Expected LVGL 9.5.0 in build\desktop\lvgl'
    }
    if (!(Test-Path 'lvgl\src\lv_init.c')) {
        git -C lvgl sparse-checkout set src
        if ($LASTEXITCODE) { throw 'LVGL checkout failed' }
    }
    $target = 'LCD349.exe'
    $options = @()
    if ($Amoled216) {
        $target = 'LCD216.exe'
        $app = (Resolve-Path '..\..\..\..\2.16\2.16-esp32\main').Path
        $options = @("APP216=$($app.Replace('\','/'))")
    }
    mingw32-make -s -j8 -f ..\..\simulator\Makefile @options $target
    if ($LASTEXITCODE) { throw 'Simulator build failed' }
    if (!$BuildOnly) { Start-Process (Join-Path $dir $target) }
} finally {
    Pop-Location
}
