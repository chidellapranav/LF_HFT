param(
    [Parameter(Mandatory=$true)][string]$Path,
    [Parameter(Mandatory=$true)][string]$Symbol
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)

# Read a local filing without resolving external entities or downloading taxonomies.
$settings = [System.Xml.XmlReaderSettings]::new()
$settings.DtdProcessing = [System.Xml.DtdProcessing]::Prohibit
$settings.XmlResolver = $null
$settings.MaxCharactersInDocument = 20000000
$reader = [System.Xml.XmlReader]::Create((Resolve-Path -LiteralPath $Path).Path, $settings)
try {
    $doc = [System.Xml.XmlDocument]::new()
    $doc.XmlResolver = $null
    $doc.Load($reader)
} finally { $reader.Dispose() }

if ($doc.DocumentElement.LocalName -ne 'xbrl') { throw 'Expected an XBRL instance document' }
$facts = @($doc.DocumentElement.ChildNodes | Where-Object { $_.NodeType -eq 'Element' -and $_.NamespaceURI -match '^https?://(www\.)?sebi\.gov\.in/xbrl/' -and $_.HasAttribute('contextRef') })
$contexts = @{}
foreach ($c in $doc.SelectNodes('/*/*[local-name()="context"]')) {
    if ($c.SelectNodes('.//*[local-name()="explicitMember" or local-name()="typedMember" or local-name()="segment"]').Count -gt 0) { continue }
    $identifier = $c.SelectSingleNode('./*[local-name()="entity"]/*[local-name()="identifier"]')
    if ($null -eq $identifier -or $identifier.InnerText.Trim().ToUpperInvariant() -ne $Symbol.ToUpperInvariant()) { continue }
    $period = $c.SelectSingleNode('./*[local-name()="period"]')
    if ($null -eq $period) { continue }
    $start = $period.SelectSingleNode('./*[local-name()="startDate"]')
    $end = $period.SelectSingleNode('./*[local-name()="endDate"]')
    $instant = $period.SelectSingleNode('./*[local-name()="instant"]')
    $contexts[$c.GetAttribute('id')] = [ordered]@{ start = if($start){$start.InnerText}else{''}; end = if($end){$end.InnerText}else{''}; instant = if($instant){$instant.InnerText}else{''} }
}
if ($contexts.Count -eq 0) { throw "No non-dimensional reporting context verified for NSE symbol $Symbol" }

function Get-Fact([string]$Name, [string]$Context) {
    $matches = @($facts | Where-Object { $_.LocalName -eq $Name -and $_.GetAttribute('contextRef') -eq $Context -and $_.GetAttribute('nil','http://www.w3.org/2001/XMLSchema-instance') -ne 'true' })
    if ($matches.Count -ne 1) { return $null }
    return $matches[0]
}
function Get-Text([string]$Name, [string]$Context) {
    $node = Get-Fact $Name $Context
    if($null -ne $node) { return $node.InnerText.Trim() }
    return $null
}

$units = @{}
foreach ($u in $doc.SelectNodes('/*/*[local-name()="unit"]')) {
    $measures = @($u.SelectNodes('.//*[local-name()="measure"]') | ForEach-Object { $_.InnerText.Trim() })
    if ($measures.Count -eq 1 -and $measures[0] -match '(^|:)INR$') { $units[$u.GetAttribute('id')] = 'INR' }
    if ($measures.Count -eq 2 -and $measures[0] -match '(^|:)INR$' -and $measures[1] -match '(^|:)shares$' -and $u.SelectSingleNode('./*[local-name()="divide"]')) { $units[$u.GetAttribute('id')] = 'INRPerShare' }
}
function Get-Numeric([string[]]$Names, [string]$Context, [string]$Unit = 'INR') {
    if (-not $Context) { return $null }
    foreach($name in $Names) {
        $node = Get-Fact $name $Context
        if ($null -eq $node -or $units[$node.GetAttribute('unitRef')] -ne $Unit) { continue }
        $number = 0.0
        if ([double]::TryParse($node.InnerText.Trim(),[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture,[ref]$number) -and -not [double]::IsNaN($number) -and -not [double]::IsInfinity($number)) {
            return $number
        }
    }
    return $null
}

$primary = @()
foreach($id in $contexts.Keys) {
    $c=$contexts[$id]
    if (-not $c.start -or -not $c.end) { continue }
    $reportedStart=Get-Text 'DateOfStartOfReportingPeriod' $id
    $reportedEnd=Get-Text 'DateOfEndOfReportingPeriod' $id
    if ($reportedStart -eq $c.start -and $reportedEnd -eq $c.end -and (Get-Text 'Symbol' $id) -eq $Symbol) { $primary += $id }
}
if ($primary.Count -ne 1) { throw 'Could not uniquely identify the primary NSE reporting period in this XBRL file' }
$id=$primary[0]; $c=$contexts[$id]
$start=[datetime]::ParseExact($c.start,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture)
$end=[datetime]::ParseExact($c.end,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture)
if ($end -lt $start -or $end -gt [datetime]::UtcNow.AddMinutes(330).Date) { throw 'Invalid or future financial reporting period' }
$scope=Get-Text 'NatureOfReportStandaloneConsolidated' $id
if ($scope -notin @('Consolidated','Standalone','Non-Consolidated')) { throw 'Financial reporting scope is unavailable or ambiguous' }
$balance=@($contexts.Keys | Where-Object { $contexts[$_].instant -eq $c.end })
$balanceId=if($balance.Count -eq 1){$balance[0]}else{''}
$prior=@($contexts.Keys | Where-Object {
    $x=$contexts[$_]
    if (-not $x.start -or -not $x.end) { return $false }
    try { $ps=[datetime]::ParseExact($x.start,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture);$pe=[datetime]::ParseExact($x.end,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture) } catch { return $false }
    return [math]::Abs(($ps-$start.AddYears(-1)).TotalDays) -le 3 -and [math]::Abs(($pe-$end.AddYears(-1)).TotalDays) -le 3
})
$priorId=if($prior.Count -eq 1){$prior[0]}else{''}
$previousQuarter=@($contexts.Keys | Where-Object {
    $x=$contexts[$_]
    if (-not $x.start -or -not $x.end -or ($end-$start).Days -lt 75 -or ($end-$start).Days -gt 105) { return $false }
    try { $ps=[datetime]::ParseExact($x.start,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture);$pe=[datetime]::ParseExact($x.end,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture) } catch { return $false }
    return ($start-$pe).Days -eq 1 -and ($pe-$ps).Days -ge 75 -and ($pe-$ps).Days -le 105
})
$previousQuarterId=if($previousQuarter.Count -eq 1){$previousQuarter[0]}else{''}
$profitName=if($null -ne (Get-Numeric @('ProfitLossForPeriod') $id)){'ProfitLossForPeriod'}else{'ProfitOrLossAttributableToOwnersOfParent'}
$epsName=if($null -ne (Get-Numeric @('BasicEarningsLossPerShareFromContinuingAndDiscontinuedOperations') $id 'INRPerShare')){'BasicEarningsLossPerShareFromContinuingAndDiscontinuedOperations'}else{'BasicEarningsLossPerShareFromContinuingOperations'}
$output=[ordered]@{
    symbol=$Symbol.ToUpperInvariant(); company=Get-Text 'NameOfTheCompany' $id; scope=$scope
    audit=Get-Text 'WhetherResultsAreAuditedOrUnaudited' $id; period=Get-Text 'TypeOfReportingPeriod' $id
    start=$c.start; end=$c.end; days=($end-$start).Days+1
    revenue=Get-Numeric @('RevenueFromOperations') $id
    profit=Get-Numeric @($profitName) $id; profitMetric=$profitName; eps=Get-Numeric @($epsName) $id 'INRPerShare'; epsMetric=$epsName
    parentProfit=Get-Numeric @('ProfitOrLossAttributableToOwnersOfParent') $id
    minorityProfit=Get-Numeric @('ProfitOrLossAttributableToNonControllingInterests') $id
    operatingCash=Get-Numeric @('CashFlowsFromUsedInOperatingActivities') $id
    assets=Get-Numeric @('Assets') $balanceId; liabilities=Get-Numeric @('Liabilities') $balanceId
    equity=Get-Numeric @('Equity') $balanceId; parentEquity=Get-Numeric @('EquityAttributableToOwnersOfParent','Equity') $balanceId
    cash=Get-Numeric @('CashAndCashEquivalents') $balanceId
    currentAssets=Get-Numeric @('CurrentAssets') $balanceId; currentLiabilities=Get-Numeric @('CurrentLiabilities') $balanceId
    borrowCurrent=Get-Numeric @('BorrowingsCurrent') $balanceId; borrowNoncurrent=Get-Numeric @('BorrowingsNoncurrent') $balanceId
    priorRevenue=Get-Numeric @('RevenueFromOperations') $priorId; priorProfit=Get-Numeric @($profitName) $priorId
    priorEnd=if($priorId){$contexts[$priorId].end}else{$null}
    previousQuarterRevenue=Get-Numeric @('RevenueFromOperations') $previousQuarterId
    previousQuarterProfit=Get-Numeric @($profitName) $previousQuarterId
    materials=Get-Numeric @('CostOfMaterialsConsumed') $id
    previousQuarterMaterials=Get-Numeric @('CostOfMaterialsConsumed') $previousQuarterId
}
$output | ConvertTo-Json -Compress -Depth 4
