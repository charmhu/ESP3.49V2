$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root 'build\desktop'
$main = Join-Path $root 'main'
$sim = Join-Path $root 'simulator'
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("lcd349-ui-test-" + [guid]::NewGuid())
try {
    New-Item -ItemType Directory -Path $temp | Out-Null
    $exe = Join-Path $temp 'test_ui.exe'
    $fonts = Get-ChildItem -LiteralPath (Join-Path $main 'fonts') -Filter 'lv_font_zh*.c' | ForEach-Object { $_.FullName }
    $args = @('-std=gnu11', '-O1', '-DLV_CONF_SKIP', '-DLV_COLOR_DEPTH=16',
              '-DLV_DPI_DEF=130', '-DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB',
              '-I', (Join-Path $build 'lvgl'), '-I', $sim, '-I', $main,
              (Join-Path $PSScriptRoot 'test_ui_host.c'), (Join-Path $main 'hjh_splash.c'))
    $args += $fonts
    $args += @((Join-Path $build 'liblvgl.a'), '-o', $exe)
    & gcc @args
    if ($LASTEXITCODE -ne 0) { throw 'UI host test compilation failed' }
    & $exe
    if ($LASTEXITCODE -ne 0) { throw 'UI host tests failed' }
} finally {
    if (Test-Path -LiteralPath $temp) {
        Remove-Item -LiteralPath $temp -Recurse -Force
    }
}
