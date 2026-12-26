param([Parameter(Mandatory=$true)][ValidateSet('bis','worldbank')][string]$Kind,
      [Parameter(Mandatory=$true)][string]$Path)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
Add-Type -AssemblyName System.IO.Compression.FileSystem
$culture = [Globalization.CultureInfo]::InvariantCulture
$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Path).Path)
function Emit($Date, $Name, $Value, $Lag) {
    $number = 0.0
    if ($Date -ge [datetime]'1999-01-01' -and [double]::TryParse($Value,[Globalization.NumberStyles]::Float,$culture,[ref]$number) -and -not [double]::IsNaN($number) -and -not [double]::IsInfinity($number)) {
        'GLOBAL,{0},{1},{2}' -f $Date.AddDays($Lag).ToString('yyyy-MM-dd'),$Name,$number.ToString('R',$culture)
    }
}
function Read-Xml($Name) {
    $entry = $zip.GetEntry($Name)
    if (!$entry -or $entry.Length -gt 50000000) { throw "Invalid workbook entry $Name" }
    $stream = $entry.Open()
    $settings = [Xml.XmlReaderSettings]::new()
    $settings.DtdProcessing = [Xml.DtdProcessing]::Prohibit
    $settings.XmlResolver = $null
    $settings.MaxCharactersInDocument = 50000000
    $reader = [Xml.XmlReader]::Create($stream,$settings)
    try { $doc = [Xml.XmlDocument]::new(); $doc.XmlResolver=$null; $doc.Load($reader); return ,$doc }
    finally { $reader.Dispose(); $stream.Dispose() }
}
try {
    if ($Kind -eq 'bis') {
        Add-Type -AssemblyName Microsoft.VisualBasic
        $entry = $zip.GetEntry('WS_CBPOL_csv_col.csv')
        if (!$entry -or $entry.Length -gt 30000000) { throw 'Invalid BIS policy-rate archive' }
        $parser = [Microsoft.VisualBasic.FileIO.TextFieldParser]::new($entry.Open())
        $parser.SetDelimiters(',')
        try {
            $header = $parser.ReadFields()
            $columns = for ($i=0; $i -lt $header.Length; $i++) { if ($header[$i] -match '^\d{4}-\d{2}-\d{2}$' -and $header[$i] -ge '1999-01-01') { $i } }
            $seen=@{}
            while (!$parser.EndOfData) {
                $row = $parser.ReadFields()
                if ($row[0] -ne 'D' -or $row[2] -notin @('IN','US')) { continue }
                if ($seen.ContainsKey($row[2])) { throw 'Ambiguous BIS country series' }
                $seen[$row[2]]=1
                $name = if ($row[2] -eq 'IN') {'repo_rate'} else {'fed_rate'}
                foreach ($i in $columns) { if ($row[$i]) { Emit ([datetime]::ParseExact($header[$i],'yyyy-MM-dd',$culture)) $name $row[$i] 7 } }
            }
            if ($seen.Count -ne 2) { throw 'India or US policy rate missing' }
        } finally { $parser.Dispose() }
    } else {
        $strings = @( (Read-Xml 'xl/sharedStrings.xml').SelectNodes('//*[local-name()="si"]') | ForEach-Object { ($_.SelectNodes('.//*[local-name()="t"]') | ForEach-Object {$_.InnerText}) -join '' } )
        $sheet = Read-Xml 'xl/worksheets/sheet2.xml'
        function Cell($Node) {
            $v = $Node.SelectSingleNode('./*[local-name()="v"]')
            if (!$v) { return '' }
            if ($Node.GetAttribute('t') -eq 's') { return $strings[[int]$v.InnerText] }
            return $v.InnerText
        }
        $names = @{'Crude oil, Brent'='oil_usd'; 'Coal, Australian'='coal_usd'; 'Gold'='gold_usd'; 'Copper'='copper_usd'; 'Aluminum'='aluminum_usd'}
        $columns=@{}
        foreach ($c in $sheet.SelectNodes('//*[local-name()="row"][@r="5"]/*[local-name()="c"]')) {
            $label = (Cell $c).Trim()
            if ($names.ContainsKey($label)) { $columns[($c.GetAttribute('r') -replace '\d','')] = $names[$label] }
        }
        if ($columns.Count -ne 5) { throw 'Required Pink Sheet commodity columns missing' }
        foreach ($row in $sheet.SelectNodes('//*[local-name()="row"]')) {
            $cells = $row.SelectNodes('./*[local-name()="c"]')
            if (!$cells.Count) {continue}
            $period = Cell $cells[0]
            if ($period -notmatch '^(\d{4})M(\d{2})$' -or [int]$Matches[1] -lt 1999) {continue}
            $date = [datetime]::new([int]$Matches[1],[int]$Matches[2],1)
            foreach ($c in $cells) {
                $col = $c.GetAttribute('r') -replace '\d',''
                if ($columns.ContainsKey($col)) { Emit $date $columns[$col] (Cell $c) 45 }
            }
        }
    }
} finally { $zip.Dispose() }
