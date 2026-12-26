import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdir, mkdtemp, writeFile, readFile } from 'node:fs/promises';
import { resolveCompany, technicalIndicators, parseRss, parseFinancialFile, importTrainingFilings } from '../src/analysis_data.mjs';
import { calendarRows, fxRows } from '../src/macro_data.mjs';

test('Macro observations have conservative availability dates and calendar coverage is explicit',()=>{
    assert.equal(fxRows('observation_date,DEXINUS\n2026-01-01,.\n2026-01-02,90.20\n'),'GLOBAL,2026-01-09,usd_inr,90.2\n');
    const rows=calendarRows().trim().split('\n');
    assert.ok(rows.includes('GLOBAL,2026-01-20,fed_meeting_30d,1'));
    assert.ok(rows.includes('GLOBAL,2025-03-27,rbi_meeting_30d,1'));
    assert.ok(!rows.some(r=>r.includes('2025-03-26,rbi_meeting_30d')));
    assert.equal(new Set(rows.map(row=>row.split(',').slice(0,3).join(','))).size,rows.length);
});

test('NSE reference lookup never silently selects an ambiguous issuer',()=>{
    const csv='SYMBOL,NAME OF COMPANY,SERIES,ISIN NUMBER\nTCS,Tata Consultancy Services Limited,EQ,INE000000001\nTATAMOTORS,Tata Motors Limited,EQ,INE000000002\n';
    assert.equal(resolveCompany(csv,'Tata Consultancy Services').identity.symbol,'TCS');
    assert.equal(resolveCompany(csv,'tcs').identity.name,'Tata Consultancy Services Limited');
    const ambiguous=resolveCompany(csv,'Tata');
    assert.equal(ambiguous.identity,null);
    assert.equal(ambiguous.suggestions.length,2);
});

test('Wilder indicators handle flat prices and reject duplicate candles',()=>{
    const bars=Array.from({length:60},(_,i)=>({date:new Date(Date.UTC(2025,0,1+i)).toISOString().slice(0,10),open:100,high:101,low:99,close:100}));
    const result=technicalIndicators(bars);
    assert.equal(result.rsi,50);assert.ok(Math.abs(result.atr-2)<1e-12);assert.equal(result.sma20,100);assert.equal(result.sma50,100);
    assert.throws(()=>technicalIndicators([...bars,bars[0]]),/validation/);
});

test('Public RSS entries retain issuer and official link metadata',()=>{
    const entries=parseRss('<rss><channel><item><title>Company &amp; Co</title><link>https://nsearchives.nseindia.com/corporate/xbrl/a.xml</link><description>Audited</description><pubDate>25-Dec-2026 12:00:00</pubDate></item></channel></rss>');
    assert.deepEqual(entries,[{title:'Company & Co',link:'https://nsearchives.nseindia.com/corporate/xbrl/a.xml',description:'Audited',published:'25-Dec-2026 12:00:00'}]);
    assert.throws(()=>parseRss('<html>Error</html>'),/not an RSS/);
});

test('XBRL parser verifies issuer, statement period, units and comparable contexts',async()=>{
    await mkdir('build',{recursive:true});const directory=await mkdtemp('build/xbrl-fixture-');
    const file=`${directory}/statement.xml`;
    const ctx=(id,start,end)=>`<xbrli:context id="${id}"><xbrli:entity><xbrli:identifier scheme="http://www.sebi.gov.in/in-capmkt/Symbol">TCS</xbrli:identifier></xbrli:entity><xbrli:period>${start?`<xbrli:startDate>${start}</xbrli:startDate><xbrli:endDate>${end}</xbrli:endDate>`:`<xbrli:instant>${end}</xbrli:instant>`}</xbrli:period></xbrli:context>`;
    const fact=(tag,context,value,unit='')=>`<in-capmkt:${tag} contextRef="${context}"${unit?` unitRef="${unit}"`:''}>${value}</in-capmkt:${tag}>`;
    const xml=`<xbrli:xbrl xmlns:xbrli="http://www.xbrl.org/2003/instance" xmlns:in-capmkt="http://www.sebi.gov.in/xbrl/2026-01-31/in-capmkt" xmlns:iso4217="http://www.xbrl.org/2003/iso4217">${ctx('r','2025-04-01','2026-03-31')}${ctx('prior','2024-04-01','2025-03-31')}${ctx('b','','2026-03-31')}
    <xbrli:unit id="INR"><xbrli:measure>iso4217:INR</xbrli:measure></xbrli:unit><xbrli:unit id="EPS"><xbrli:divide><xbrli:unitNumerator><xbrli:measure>iso4217:INR</xbrli:measure></xbrli:unitNumerator><xbrli:unitDenominator><xbrli:measure>xbrli:shares</xbrli:measure></xbrli:unitDenominator></xbrli:divide></xbrli:unit>
    ${fact('Symbol','r','TCS')}${fact('NameOfTheCompany','r','Tata Consultancy Services Limited')}${fact('DateOfStartOfReportingPeriod','r','2025-04-01')}${fact('DateOfEndOfReportingPeriod','r','2026-03-31')}${fact('NatureOfReportStandaloneConsolidated','r','Consolidated')}${fact('WhetherResultsAreAuditedOrUnaudited','r','Audited')}${fact('RevenueFromOperations','r',100000000,'INR')}${fact('ProfitLossForPeriod','r',10000000,'INR')}${fact('ProfitOrLossAttributableToOwnersOfParent','r',9500000,'INR')}${fact('BasicEarningsLossPerShareFromContinuingAndDiscontinuedOperations','r',20,'EPS')}${fact('RevenueFromOperations','prior',80000000,'INR')}${fact('ProfitLossForPeriod','prior',7000000,'INR')}${fact('Assets','b',300000000,'INR')}${fact('Equity','b',200000000,'INR')}${fact('CashAndCashEquivalents','b',10000000,'INR')}
    </xbrli:xbrl>`;
    await writeFile(file,xml);
    const parsed=await parseFinancialFile(file,'TCS');
    assert.equal(parsed.scope,'Consolidated');assert.equal(parsed.days,365);assert.equal(parsed.profit,10000000);assert.equal(parsed.parentProfit,9500000);assert.equal(parsed.eps,20);assert.equal(parsed.priorRevenue,80000000);assert.equal(parsed.assets,300000000);assert.equal(parsed.borrowCurrent,null);
    await assert.rejects(parseFinancialFile(file,'INFY'),/No non-dimensional reporting context|Command failed/);
    const quarter=xml.replaceAll('2025-04-01','2026-01-01').replaceAll('2024-04-01','2025-01-01');
    await writeFile(`${directory}/quarter.xml`,quarter);
    const manifest=`${directory}/manifest.json`;
    await writeFile(manifest,JSON.stringify([{symbol:'TCS',available_date:'2026-04-15',file:'quarter.xml',factors:{orderbook_qoq:.2}}]));
    await importTrainingFilings(manifest,directory);
    const factors=await readFile(`${directory}/ml_factors.csv`,'utf8');
    assert.ok(factors.includes('TCS,2026-04-15,net_margin,0.1'));
    assert.ok(factors.includes('TCS,2026-04-15,orderbook_qoq,0.2'));
    assert.ok(factors.includes('TCS,2026-04-15,revenue_yoy,0.25'));
});
