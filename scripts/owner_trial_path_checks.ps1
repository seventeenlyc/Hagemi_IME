# Pure read-only path check, shared with the handoff instructions.
function Assert-PlainPath([string]$path,[bool]$directory) {
    $full = [IO.Path]::GetFullPath($path)
    $item = Get-Item -LiteralPath $full -Force -ErrorAction Stop
    if ($item.PSIsContainer -ne $directory -or
        ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "路径异常：$full" }
    $parent = [IO.Path]::GetDirectoryName($full)
    while ($parent) {
        $ancestor = Get-Item -LiteralPath $parent -Force -ErrorAction Stop
        if (-not $ancestor.PSIsContainer -or
            ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "上级目录异常：$parent" }
        $next = [IO.Path]::GetDirectoryName($parent)
        if ($next -eq $parent) { break }
        $parent = $next
    }
}
