import { mkdir, readFile, readdir, writeFile, unlink, stat, rename } from 'node:fs/promises';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import { createHash } from 'node:crypto';

const exec = promisify(execFile);
const exchangeMaster='https://nsearchives.nseindia.com/content/equities/EQUITY_L.csv';
const filingPage='https://www.nseindia.in/companies-listing/corporate-integrated-filing';
const disclosurePage='https://www.sebi.gov.in/curation/corporate_filings.html';
const rssBase='https://nsearchives.nseindia.com/content/RSS/';
const tickerPattern=/^[A-Z0-9][A-Z0-9&._-]{0,24}$/;
const requestPattern=/^[0-9-]{5,80}$/;
const financialScript=fileURLToPath(new URL('./financials.ps1',import.meta.url));
const safe=value=>String(value??'Unavailable').replace(/[\x00-\x1f\x7f]/g,' ').trim();
const finite=value=>typeof value==='number'&&Number.isFinite(value);
const n=(value,digits=2)=>finite(value)?value.toLocaleString('en-IN',{minimumFractionDigits:digits,maximumFractionDigits:digits}):'Unavailable';
const pct=value=>finite(value)?`${n(value)}%`:'Unavailable';
const signed=value=>finite(value)?`${value>0?'+':''}${n(value)}%`:'Unavailable';
const crore=value=>finite(value)?`INR ${n(value/1e7)} crore`:'Unavailable';
const today=()=>new Date(Date.now()+330*60000).toISOString().slice(0,10);

function csvRow(line) {
    const result=[]; let cell='',quoted=false;
    for(let i=0;i<line.length;i++) {const c=line[i];if(c==='"') {if(quoted&&line[i+1]==='"'){cell+='"';i++;}else quoted=!quoted;}else if(c===','&&!quoted){result.push(cell.trim());cell='';}else cell+=c;}
    if(quoted) throw new Error('Malformed reference-list CSV');
    result.push(cell.trim());return result;
}
function normalizeName(value) {return safe(value).toUpperCase().replace(/\b(LIMITED|LTD|THE)\b/g,'').replace(/[^A-Z0-9]/g,'');}
async function boundedText(url,transport=fetch,max=2_000_000) {
    const response=await transport(url,{signal:AbortSignal.timeout(15000),redirect:'error'});
    if(!response.ok) throw new Error(`HTTP ${response.status}`);
    const reader=response.body.getReader(); let bytes=0, result='';const decoder=new TextDecoder();
    try {for(;;){const {done,value}=await reader.read();if(done)break;bytes+=value.byteLength;if(bytes>max)throw new Error('Public response exceeded size limit');result+=decoder.decode(value,{stream:true});}return result+decoder.decode();}
    finally{await reader.cancel().catch(()=>{});}
}
export function resolveCompany(csv,query) {
    const lines=csv.replace(/^\uFEFF/,'').split(/\r?\n/).filter(Boolean);
    const header=csvRow(lines.shift()||'').map(s=>s.toUpperCase());
    const cols=['SYMBOL','NAME OF COMPANY','SERIES','ISIN NUMBER'].map(key=>header.indexOf(key));
    if(cols.some(c=>c<0))throw new Error('NSE reference-list schema changed');
    const rows=lines.map(csvRow).map(row=>({symbol:row[cols[0]]?.toUpperCase(),name:row[cols[1]],series:row[cols[2]],isin:row[cols[3]]})).filter(row=>tickerPattern.test(row.symbol)&&row.name&&row.series==='EQ');
    const exact=rows.filter(row=>row.symbol===query.trim().toUpperCase());
    if(exact.length===1)return {identity:exact[0],suggestions:[]};
    const key=normalizeName(query);
    const nameMatches=rows.filter(row=>normalizeName(row.name)===key);
    if(nameMatches.length===1)return {identity:nameMatches[0],suggestions:[]};
    const suggestions=rows.filter(row=>row.symbol.startsWith(query.trim().toUpperCase())||(key.length>=3&&normalizeName(row.name).includes(key))).slice(0,8);
    return {identity:null,suggestions};
}

function decodeXml(value='') {
    return value.replace(/<!\[CDATA\[([\s\S]*?)\]\]>/g,'$1').replace(/<[^>]+>/g,'').replace(/&(#x[0-9a-f]+|#\d+|amp|lt|gt|quot|apos);/gi,(_,entity)=>{
        if(entity.startsWith('#')){const code=entity[1].toLowerCase()==='x'?parseInt(entity.slice(2),16):Number(entity.slice(1));return code<=0x10ffff?String.fromCodePoint(code):'';}
        return ({amp:'&',lt:'<',gt:'>',quot:'"',apos:"'"})[entity]||'';
    }).trim();
}
export function parseRss(text) {
    if(!/<rss\b/i.test(text))throw new Error('Response is not an RSS feed');
    return [...text.matchAll(/<item\b[^>]*>([\s\S]*?)<\/item>/gi)].map(([,content])=>{
        const get=tag=>decodeXml(content.match(new RegExp(`<${tag}(?:\\s[^>]*)?>([\\s\\S]*?)<\\/${tag}>`,'i'))?.[1]);
        return {title:get('title'),link:get('link'),description:get('description'),published:get('pubDate')};
    });
}
function isOfficialFiling(url) {
    try {const u=new URL(url);return u.protocol==='https:'&&['nsearchives.nseindia.com','nsearchives.nseindia.in'].includes(u.hostname)&&u.pathname.startsWith('/corporate/xbrl/')&&/\.xml$/i.test(u.pathname)&&!u.username&&!u.password&&!u.search&&!u.hash;}catch{return false;}
}
function matchesIssuer(item,identity) {
    const key=normalizeName(item.title);
    return (identity.name&&key===normalizeName(identity.name))||safe(item.title).toUpperCase()===identity.symbol;
}

export async function parseFinancialFile(file,symbol) {
    if(!tickerPattern.test(symbol))throw new Error('Invalid symbol');
    const size=(await stat(file)).size;
    if(size===0||size>20_000_000)throw new Error('XBRL file is empty or exceeds 20 MB');
    const result=await exec('powershell.exe',['-NoLogo','-NoProfile','-NonInteractive','-ExecutionPolicy','RemoteSigned','-File',financialScript,'-Path',path.resolve(file),'-Symbol',symbol],{timeout:25000,maxBuffer:500000,windowsHide:true});
    const report=JSON.parse(result.stdout.replace(/^\uFEFF/,''));
    if(report.symbol!==symbol||!report.end||!report.scope)throw new Error('Missing validated financial identity');
    return report;
}

// Build training features only from a user-supplied, dated local filing corpus.
export async function importTrainingFilings(manifestPath,outputDirectory='data') {
    const entries=JSON.parse(await readFile(manifestPath,'utf8'));
    if(!Array.isArray(entries)||!entries.length)throw new Error('Expected an array of filing manifest entries');
    const validated=[];
    const directory=path.dirname(path.resolve(manifestPath));
    for(const entry of entries){
        const {symbol,available_date,file}=entry;
        if(!tickerPattern.test(symbol||'')||!/^\d{4}-\d{2}-\d{2}$/.test(available_date||'')||!Number.isFinite(Date.parse(available_date))||new Date(available_date).toISOString().slice(0,10)!==available_date||available_date>today()||typeof file!=='string')throw new Error('Invalid filing manifest entry');
        const source=path.resolve(directory,file);
        const report=await parseFinancialFile(source,symbol);
        if(available_date<=report.end)throw new Error(`Availability date must follow the reporting period for ${symbol}`);
        validated.push({symbol,available_date,report,source,extra:entry.factors??{}});
    }
    validated.sort((a,b)=>a.available_date.localeCompare(b.available_date));
    const seen=new Set(), scopes=new Map(), past=new Map();
    const rows=['symbol,available_date,factor,value'];
    const division=(a,b)=>finite(a)&&finite(b)&&b>0?a/b:null;
    const growth=(a,b)=>{const v=division(a,b);return finite(v)?v-1:null;};
    const extras=new Set(['orderbook_qoq','orderbook_to_revenue','raw_material_cost_qoq','raw_material_share','export_share','capacity_utilization','sector_cycle']);
    for(const item of validated){
        const {symbol,available_date,report:r,extra}=item;
        const key=`${symbol},${available_date}`;
        if(seen.has(key))throw new Error(`Duplicate availability date for ${symbol}`);seen.add(key);
        if(scopes.has(symbol)&&scopes.get(symbol)!==r.scope)throw new Error(`Mixed reporting scope for ${symbol}`);scopes.set(symbol,r.scope);
        if(r.days<76||r.days>106)continue;
        const previous=(past.get(symbol)||[]).filter(p=>Date.parse(r.start)-Date.parse(p.end)===86400000&&p.profitMetric===r.profitMetric).at(-1);
        const values={revenue_qoq:growth(r.revenue,r.previousQuarterRevenue??previous?.revenue),profit_qoq:growth(r.profit,r.previousQuarterProfit??previous?.profit),revenue_yoy:growth(r.revenue,r.priorRevenue),profit_yoy:growth(r.profit,r.priorProfit),net_margin:division(r.profit,r.revenue),cashflow_margin:division(r.operatingCash,r.revenue),debt_equity:finite(r.borrowCurrent)&&finite(r.borrowNoncurrent)?division(r.borrowCurrent+r.borrowNoncurrent,r.equity):null,raw_material_share:division(r.materials,r.revenue),raw_material_cost_qoq:growth(r.materials,r.previousQuarterMaterials??previous?.materials)};
        for(const [name,value] of Object.entries(extra)){
            if(!extras.has(name)||!finite(value))throw new Error(`Invalid supplemental factor ${name} for ${symbol}`);
            values[name]=value;
        }
        for(const [name,value] of Object.entries(values))if(finite(value))rows.push(`${key},${name},${value}`);
        past.set(symbol,[...(past.get(symbol)||[]),r]);
    }
    if(rows.length===1)throw new Error('No usable comparable quarterly financial factors');
    await mkdir(outputDirectory,{recursive:true});
    const filingDirectory=path.join(outputDirectory,'filings');
    await mkdir(filingDirectory,{recursive:true});
    for(const {symbol,source} of validated){
        const xml=await readFile(source);
        const key=createHash('sha256').update(xml).digest('hex').slice(0,16);
        const target=path.join(filingDirectory,`${symbol}-ml-${key}.xml`);
        try{await writeFile(target,xml,{flag:'wx'});await writeFile(`${target}.source`,source,{flag:'wx'});}catch(error){if(error.code!=='EEXIST')throw error;}
    }
    const target=path.join(outputDirectory,'ml_factors.csv');
    await writeFile(target+'.tmp',rows.join('\n')+'\n');
    await rename(target+'.tmp',target);
    console.log(`Imported ${rows.length-1} measured point-in-time factors from ${validated.length} verified local filings.`);
}
async function parseRemoteFiling(url,symbol,transport) {
    if(!isOfficialFiling(url))throw new Error('Use an official NSE XBRL document URL');
    const xml=await boundedText(url,transport,20_000_000);
    await mkdir('data',{recursive:true});
    const temp=`data/filing-${process.pid}-${Date.now()}.tmp`;
    await writeFile(temp,xml,{flag:'wx'});
    try{
        const report=await parseFinancialFile(temp,symbol);
        await mkdir('data/filings',{recursive:true});
        const key=createHash('sha256').update(url).digest('hex').slice(0,16);
        const stored=`data/filings/${symbol}-rss-${key}.xml`;
        try{await writeFile(stored,xml,{flag:'wx'});await writeFile(`${stored}.source`,url,{flag:'wx'});}catch(error){if(error.code!=='EEXIST')throw error;}
        return {report,source:url,origin:'official public RSS filing'};
    }finally{await unlink(temp).catch(()=>{});}
}
export async function importFiling(symbol,requestId) {
    if(!tickerPattern.test(symbol)||!requestPattern.test(requestId))throw new Error('Invalid filing import request');
    const request=`data/filing-request-${requestId}.txt`;
    const source=(await readFile(request,'utf8')).trim();
    let xml;
    if(source.startsWith('https://')){if(!isOfficialFiling(source))throw new Error('Use an official NSE XBRL URL, or a local XBRL file');xml=await boundedText(source,fetch,20_000_000);}
    else{const info=await stat(source);if(!info.isFile()||info.size===0||info.size>20_000_000||!/[.](xml|xbrl)$/i.test(source))throw new Error('Choose a local .xml or .xbrl filing up to 20 MB');xml=await readFile(source,'utf8');}
    await mkdir('data/filings',{recursive:true});
    const temp=`data/filing-${requestId}.tmp`, target=`data/filings/${symbol}-${requestId}.xml`;
    await writeFile(temp,xml,{flag:'wx'});
    try {
        const report=await parseFinancialFile(temp,symbol);
        await writeFile(target,xml,{flag:'wx'});
        await writeFile(`${target}.source`,source,{flag:'wx'});
        console.log(`Verified ${symbol} | ${report.scope} | reporting period ${report.start} to ${report.end}\nSaved ${target}`);
    } finally {await unlink(temp).catch(()=>{});await unlink(request).catch(()=>{});}
}

async function collectFilings(identity,transport) {
    const available=[],issues=[],links=[];
    const feeds=['Integrated_Filing_Financials.xml','Annual_Reports.xml','Financial_Results.xml','Shareholding_Pattern.xml'];
    const rss=await Promise.allSettled(feeds.map(async file=>({file,items:parseRss(await boundedText(rssBase+file,transport))})));
    for(let i=0;i<rss.length;i++){
        if(rss[i].status==='rejected'){issues.push(`RSS ${feeds[i]} unavailable: ${rss[i].reason.message}`);continue;}
        const found=rss[i].value.items.filter(item=>matchesIssuer(item,identity));
        for(const item of found.slice(0,3))links.push({...item,feed:feeds[i]});
    }
    for(const item of links.filter(item=>isOfficialFiling(item.link)).slice(0,3)){
        try{available.push(await parseRemoteFiling(item.link,identity.symbol,transport));}catch(error){issues.push(`Official filing could not be validated: ${safe(error.message)}`);}
    }
    try{
        const filenames=(await readdir('data/filings')).filter(file=>file===`${identity.symbol}.xml`||(file.startsWith(`${identity.symbol}-`)&&file.endsWith('.xml')));
        for(const file of filenames.sort().reverse()){
            try{
                const local=path.join('data/filings',file);
                let source=local;try{source=(await readFile(`${local}.source`,'utf8')).trim();}catch{}
                if(available.some(item=>item.source===source))continue;
                const report=await parseFinancialFile(local,identity.symbol);
                available.push({report,source,origin:'locally retained verified filing'});
            }catch(error){issues.push(`Local filing ${file}: ${safe(error.message)}`);}
        }
    }catch(error){if(error.code!=='ENOENT')issues.push(`Local filings: ${safe(error.message)}`);}
    available.sort((a,b)=>b.report.end.localeCompare(a.report.end)||Number(b.report.scope==='Consolidated')-Number(a.report.scope==='Consolidated')||b.report.days-a.report.days);
    const annuals=available.filter(x=>x.report.days>=350&&x.report.days<=380&&x.report.scope===available[0].report.scope).filter((x,i,rows)=>i===rows.findIndex(row=>row.report.end===x.report.end)).slice(0,5);
    return {latest:available[0]||null,annual:annuals[0]||null,annuals,links,issues};
}

export function technicalIndicators(rows) {
    if(!Array.isArray(rows)||rows.length<20)return null;
    const bars=rows.map(row=>({date:row.date,open:row.open,high:row.high,low:row.low,close:row.close})).sort((a,b)=>String(a.date).localeCompare(String(b.date)));
    if(bars.some((b,i)=>!/^\d{4}-\d{2}-\d{2}$/.test(b.date)||![b.open,b.high,b.low,b.close].every(finite)||b.low<=0||b.low>Math.min(b.open,b.close)||b.high<Math.max(b.open,b.close)||(i&&b.date===bars[i-1].date)))throw new Error('Daily candle payload failed validation');
    const prices=bars.map(b=>b.close),mean=values=>values.reduce((sum,x)=>sum+x,0)/values.length;
    const sma=period=>prices.length>=period?mean(prices.slice(-period)):null;
    let gain=0,loss=0,atr=0;
    for(let i=1;i<bars.length;i++){
        const move=prices[i]-prices[i-1],tr=Math.max(bars[i].high-bars[i].low,Math.abs(bars[i].high-prices[i-1]),Math.abs(bars[i].low-prices[i-1]));
        if(i<=14){gain+=Math.max(0,move)/14;loss+=Math.max(0,-move)/14;atr+=tr/14;}
        else{gain=(gain*13+Math.max(0,move))/14;loss=(loss*13+Math.max(0,-move))/14;atr=(atr*13+tr)/14;}
    }
    const rsi=gain===0&&loss===0?50:loss===0?100:100-100/(1+gain/loss);
    return {from:bars[0].date,date:bars.at(-1).date,close:prices.at(-1),sma20:sma(20),sma50:sma(50),rsi,atr,count:bars.length};
}

function appendFinancial(lines,filings,price) {
    lines.push('\nFUNDAMENTAL ANALYSIS | OFFICIAL FILED STATEMENTS');
    const f=filings.latest?.report;
    if(!f){lines.push('Coverage: UNAVAILABLE. No verified matching financial statement in recent public feeds or local imported filings.','Open the official integrated filings page, select the symbol, and import its XBRL link or downloaded XML with the filing command.');}
    else {
        lines.push(`${safe(f.company||f.symbol)} | ${safe(f.scope)} | ${safe(f.audit)} | ${f.start} to ${f.end} (${f.days} calendar days)`,`Filing source: ${safe(filings.latest.source)} | ${safe(filings.latest.origin)}`);
        const growth=(v,p)=>finite(v)&&finite(p)&&p>0?(v/p-1)*100:null;
        const ratio=(a,b)=>finite(a)&&finite(b)&&b>0?a/b:null;
        const profitLabel=f.profitMetric==='ProfitOrLossAttributableToOwnersOfParent'?'Profit attributable to parent shareholders':'Reported net profit for period';
        const epsLabel=f.epsMetric==='BasicEarningsLossPerShareFromContinuingAndDiscontinuedOperations'?'Reported period basic EPS (total)':'Reported period basic EPS (continuing)';
        for(const [label,value] of [['Revenue from operations',crore(f.revenue)],[profitLabel,crore(f.profit)],['Year-over-year comparable revenue growth',signed(growth(f.revenue,f.priorRevenue))],['Year-over-year comparable profit growth',signed(growth(f.profit,f.priorProfit))],['Profit / revenue (reported basis)',pct(finite(ratio(f.profit,f.revenue))?ratio(f.profit,f.revenue)*100:null)],['Operating cash flow',crore(f.operatingCash)],[epsLabel,finite(f.eps)?`INR ${n(f.eps)}`:'Unavailable'],['Total assets',crore(f.assets)],['Total liabilities',crore(f.liabilities)],['Reported equity',crore(f.equity)],['Cash and equivalents',crore(f.cash)],['Current ratio',n(ratio(f.currentAssets,f.currentLiabilities))],['Borrowings / equity',n(finite(f.borrowCurrent)&&finite(f.borrowNoncurrent)?ratio(f.borrowCurrent+f.borrowNoncurrent,f.equity):null)]])lines.push(`  ${label.padEnd(44)} ${value}`);
        if(finite(f.profit)&&finite(f.operatingCash)&&f.profit>0&&f.operatingCash<0)lines.push('  Review: positive reported profit but negative operating cash flow during this period.');
        lines.push(`  Quarter-over-quarter comparable revenue growth ${signed(growth(f.revenue,f.previousQuarterRevenue))}`,`  Quarter-over-quarter comparable profit growth ${signed(growth(f.profit,f.previousQuarterProfit))}`,`  Materials consumed / operating revenue ${pct(finite(ratio(f.materials,f.revenue))?ratio(f.materials,f.revenue)*100:null)}`);
        if(finite(f.parentProfit))lines.push(`  Profit attributable to parent shareholders: ${crore(f.parentProfit)}`);
        if(finite(f.minorityProfit))lines.push(`  Profit attributable to minority shareholders: ${crore(f.minorityProfit)}`);
        if(f.profitMetric==='ProfitLossForPeriod'&&finite(f.profit)&&finite(f.parentProfit)&&finite(f.minorityProfit)&&Math.abs(f.profit-f.parentProfit-f.minorityProfit)>Math.max(1000,Math.abs(f.profit)*0.01))lines.push('  DATA QUALITY: total profit and reported shareholder attribution do not reconcile; inspect the underlying revised filing.');
        if(finite(f.parentProfit)&&finite(f.eps)&&((f.parentProfit<=0&&f.eps>0)||(f.parentProfit>0&&f.eps<0)))lines.push('  DATA QUALITY: reported basic EPS and parent profit direction conflict. Earnings-based valuation is withheld for this filing.');
        if(finite(f.profit)&&f.profit<0)lines.push('  Review: reported loss in this period.');
        if(Date.parse(today())-Date.parse(f.end)>200*86400000)lines.push('  Review: reporting period is more than 200 calendar days old; check for newer filings.');
        if(f.scope!=='Consolidated')lines.push('  Scope: standalone results may omit subsidiaries.');
        lines.push('  Liquidity/leverage ratios need sector context, particularly for banks and NBFCs. Missing fields remain unavailable.');
    }
    const annual=filings.annual?.report;
    if(filings.annuals.length){
        lines.push(`\nANNUAL FINANCIAL TREND | ${filings.annuals.length} verified full-year period(s), common reporting scope`);
        lines.push('YEAR END       REVENUE (CR)      PROFIT (CR)       EPS (INR)');
        for(const item of filings.annuals){const year=item.report;lines.push(`${year.end.padEnd(12)} ${n(finite(year.revenue)?year.revenue/1e7:null).padStart(16)} ${n(finite(year.profit)?year.profit/1e7:null).padStart(16)} ${n(year.eps).padStart(15)}\n  Source: ${safe(item.source)}`);}
        if(filings.annuals.length<3)lines.push('  Annual trend coverage is limited; import additional official annual financials to compare a longer business history.');
    }
    if(usableAnnualEps(annual)&&finite(price)){
        lines.push(`  Price / reported full-year EPS (${annual.end}): ${n(price/annual.eps)}x. This is based on that financial year, not a trailing-12-month calculation.`);
    }else lines.push('  Annual earnings valuation: unavailable until a sufficiently recent verified full-year EPS is supplied. Quarterly EPS is never annualized automatically.');
    lines.push(`  Official integrated filings: ${filingPage}`,`  SEBI filing links: ${disclosurePage}`);
    lines.push('\nRECENT OFFICIAL DISCLOSURES');
    if(!filings.links.length)lines.push('No matching items in the current RSS windows. Older filings or other announcements may exist.');
    for(const item of filings.links)lines.push(`  ${safe(item.published)} | ${safe(item.description||item.title)}\n    ${safe(item.link)}`);
    for(const issue of filings.issues)lines.push(`  [DATA GAP] ${safe(issue)}`);
}

function usableAnnualEps(f) {
    if(f?.epsMetric!=='BasicEarningsLossPerShareFromContinuingAndDiscontinuedOperations'||!finite(f.eps)||f.eps<=0||Date.parse(today())-Date.parse(f.end)>550*86400000)return false;
    if(finite(f.parentProfit)&&f.parentProfit<=0)return false;
    if(f.profitMetric==='ProfitLossForPeriod'&&finite(f.profit)&&f.profit<=0)return false;
    if(f.profitMetric==='ProfitLossForPeriod'&&finite(f.profit)&&finite(f.parentProfit)&&finite(f.minorityProfit)&&Math.abs(f.profit-f.parentProfit-f.minorityProfit)>Math.max(1000,Math.abs(f.profit)*0.01))return false;
    return true;
}

export async function makeDossier(query,duration,requestId,clients,headlineReader,transport=fetch) {
    if(!requestPattern.test(requestId)||!['SHORT','LONG'].includes(duration))throw new Error('Invalid research request');
    const issues=[];
    let identity=null;
    try {
        const result=resolveCompany(await boundedText(exchangeMaster,transport),query);
        if(!result.identity&&result.suggestions.length){console.log('Select an exact NSE ticker from the matching listings:');for(const item of result.suggestions)console.log(`  ${item.symbol} | ${item.name}`);throw new Error('Company name is ambiguous; enter an exact ticker');}
        identity=result.identity;
    }catch(error){if(error.message.includes('ambiguous'))throw error;issues.push(`NSE company list: ${safe(error.message)}`);}
    const fallback=query.trim().toUpperCase();
    if(!identity&&!tickerPattern.test(fallback))throw new Error('Company name could not be uniquely matched; enter an exact NSE symbol');
    identity??={symbol:fallback,name:null,isin:null};
    const s=identity.symbol,values={};
    const futureDate=new Date(Date.parse(today())+90*86400000).toISOString().slice(0,10);
    async function group(client,requests){try{await client.connect();for(const [key,tool,args] of requests){try{values[key]=await client.call(tool,args);}catch(error){issues.push(`${tool}: ${safe(error.message)}`);}}}catch(error){issues.push(`${client.url||'NSE connection'}: ${safe(error.message)}`);}}
    await Promise.all([
        group(clients.live,[['quote','cm_get_stock_quote',{symbol:s}]]),
        group(clients.eod,[['performance','get_price_performance',{symbol:s}],['history','get_stock_history',{symbol:s,months:3,endDate:'today'}],['volatility','get_volatility',{symbol:s,days:duration==='LONG'?252:60}],['ma200','moving_average',{symbol:s,days:200}],['range','get_52_week_high_low',{symbol:s}],['volume','get_volume_analysis',{symbol:s,days:20}],['market','get_stock_vs_index',{symbol:s,indexName:'Nifty 50',months:duration==='LONG'?12:3,date:'today'}],['actions','get_corporate_actions',{symbol:s,fromDate:'',toDate:futureDate}]])
    ]);
    const quote=values.quote?.stock, performance=values.performance;
    const verifiedQuote=quote?.symbol===s&&quote.series==='EQ'&&finite(quote.lastTradedPrice)&&quote.lastTradedPrice>0&&/^\d{4}-\d{2}-\d{2}/.test(quote.latestTimestamp||'');
    const verifiedClose=performance?.symbol===s&&finite(performance.last_close)&&performance.last_close>0&&/^\d{4}-\d{2}-\d{2}$/.test(performance.last_date||'');
    const filings=await collectFilings(identity,transport);
    if(!identity.name&&!verifiedClose&&!verifiedQuote&&!filings.latest)throw new Error(`No verified NSE equity identity or quote for ${s}. Check the ticker and connection.`);
    if(!identity.name&&filings.latest?.report.company)identity.name=filings.latest.report.company;
    const useQuote=verifiedQuote&&(!verifiedClose||quote.latestTimestamp.slice(0,10)>performance.last_date);
    const price=useQuote?quote.lastTradedPrice:verifiedClose?performance.last_close:null;
    const asof=useQuote?quote.latestTimestamp:verifiedClose?performance.last_date:'Unavailable';
    const age=Date.parse(today())-Date.parse(asof.slice(0,10));
    const freshPrice=finite(price)&&Number.isFinite(age)&&age>=0&&age<=7*86400000?price:null;
    if(finite(price)&&!finite(freshPrice))issues.push('Latest quote is stale or its source timestamp could not be verified; a manual reference price is required.');
    const lines=[`STOCK RESEARCH | ${s}${identity.name?' | '+safe(identity.name):''}`,`Report date (IST): ${today()} | ISIN: ${safe(identity.isin)}`,`NSE price observation: INR ${n(price)} | ${safe(asof)} IST | ${useQuote?'delayed cash-market snapshot':verifiedClose?'completed daily close':'unavailable'}`,'\nTECHNICAL ANALYSIS | NSE DESCRIPTIVE STATISTICS'];
    if(verifiedQuote)lines.push(`Last traded price INR ${n(quote.lastTradedPrice)} (${safe(quote.latestTimestamp)} IST) | daily change ${signed(quote.perChange)} | day range INR ${n(quote.lowPrice)} - ${n(quote.highPrice)} | trading volume ${n(quote.volume,0)}`);
    if(verifiedClose)lines.push(`Completed close: INR ${n(performance.last_close)} (${performance.last_date})`,...Object.entries(performance.performance||{}).map(([period,v])=>`  ${safe(period)} price return: ${signed(v.return_pct)}`));
    const actions=Array.isArray(values.actions?.actions)&&values.actions.symbol===s?values.actions.actions:null;
    const lookback=duration==='LONG'?365:100;
    const priceAction=a=>/SPLIT|BONUS|DEMERGER|MERGER|CAPITAL REDUCTION|CONSOLIDATION|RIGHTS ISSUE|SCHEME OF ARRANGEMENT/i.test(`${a.actionType} ${a.purpose}`);
    const adjustments=actions?.filter(a=>priceAction(a)&&Date.parse(a.exDate)>=Date.parse(today())-lookback*86400000&&a.exDate<=today())||[];
    let technical=null;
    try{technical=technicalIndicators(values.history?.data);}catch(error){issues.push(`Daily indicators: ${safe(error.message)}`);}
    const chartAdjusted=technical&&actions?.some(a=>priceAction(a)&&a.exDate>=technical.from&&a.exDate<=technical.date);
    if(technical&&!chartAdjusted){lines.push(`Technical candle window ${technical.from} to ${technical.date} (${technical.count} sessions)`,`  20-session SMA INR ${n(technical.sma20)} | 50-session SMA INR ${n(technical.sma50)}`,`  RSI-14 ${n(technical.rsi,1)} | ${technical.rsi>=70?'elevated relative momentum':technical.rsi<=30?'depressed relative momentum':'middle range'}`,`  Wilder ATR-14 INR ${n(technical.atr)} (${pct(technical.atr/technical.close*100)} of close)`);}
    else lines.push('  Daily technical indicators unavailable or suppressed because corporate actions affect the raw candle window.');
    if(finite(values.ma200)&&!adjustments.length)lines.push(`  NSE 200-session moving average INR ${n(values.ma200)}`);
    if(values.range?.symbol===s)lines.push(`  52-week low/high INR ${n(values.range['52w_low'])} / ${n(values.range['52w_high'])}`);
    const averageVolume=values.volume?.symbol===s&&finite(values.volume.avg_volume)&&values.volume.avg_volume>0?values.volume.avg_volume:null;
    if(values.volume?.symbol===s)lines.push(`  20-session average volume: ${n(averageVolume,0)} shares | last volume relative to average: ${signed(values.volume.last_vs_avg_pct)}`);
    const v=values.volatility, measuredVol=v?.symbol===s&&finite(v.annualized_volatility_pct)?v.annualized_volatility_pct:null;
    const scenarioVol=actions&&!adjustments.length&&finite(measuredVol)&&measuredVol>=1&&measuredVol<=150&&v.days_analysed>=(duration==='LONG'?120:30)?measuredVol:null;
    lines.push(`  NSE annualized realized volatility: ${pct(measuredVol)} (${n(v?.days_analysed,0)} completed return observations)`,scenarioVol===null?'  Volatility reference unsuitable or unverified; scenario will require a separate assumption.':'  Historical volatility can be used as an explicit scenario assumption; future volatility is uncertain.');
    if(!actions)issues.push('Corporate-action check unavailable; raw technical history may contain discontinuities.');
    if(adjustments.length)lines.push('  Corporate actions in volatility window: '+adjustments.map(a=>`${a.exDate} ${safe(a.actionType)}`).join(', '));
    const benchmark=values.market;
    if(benchmark?.stock?.symbol===s)lines.push(`  ${benchmark.months}-month vs Nifty 50 (${safe(benchmark.base_date)} to ${safe(benchmark.date)}): stock ${signed(benchmark.stock.return_pct)}, index ${signed(benchmark.index?.return_pct)}, difference ${n(benchmark.outperformance_pct_points)} percentage points`,`  Reported historical beta ${n(benchmark.beta)}; correlation ${n(benchmark.correlation)}`);
    lines.push('\nCORPORATE ACTIONS | NSE');
    if(actions){for(const a of actions.slice().sort((a,b)=>String(b.exDate).localeCompare(String(a.exDate))).slice(0,8))lines.push(`  ${safe(a.exDate)}${a.exDate>today()?' (published upcoming)':''} | ${safe(a.actionType)} | ${safe(a.purpose)}`);if(!actions.length)lines.push('  No actions reported in the returned window.');if(actions.some(a=>a.exDate>today()&&priceAction(a)))lines.push('  Upcoming capital adjustment: verify the position and reference-price assumptions; scenario paths keep the share count fixed.');}
    else lines.push('  Source unavailable.');
    appendFinancial(lines,filings,price);
    lines.push('\nRECENT NEWS | PUBLIC HEADLINES');
    try{const items=await headlineReader(s,identity.name);for(const item of items.slice(0,6))lines.push(`  ${safe(item.published)} | ${safe(item.source)} | ${safe(item.title)}\n    ${safe(item.link)}`);if(!items.length)lines.push('  No matching headlines returned.');}catch(error){issues.push(`News: ${safe(error.message)}`);}
    lines.push('\nDATA QUALITY AND SOURCES','  NSE MCP: https://www.nseindia.in/nse-mcp',`  Listed company reference: ${exchangeMaster}`,`  Official disclosure feeds: https://www.nseindia.in/static/rss-feed`,'  Results use reported timestamps and scope. Historical prices exclude dividends unless the source explicitly says otherwise.');
    for(const issue of issues)lines.push(`  [DATA GAP] ${safe(issue)}`);
    const annual=filings.annual?.report;
    const eps=usableAnnualEps(annual)?annual.eps:null;
    const financialCoverage=filings.latest&&Date.parse(today())-Date.parse(filings.latest.report.end)<=200*86400000?'yes':'no';
    const header=['LFHFT_RESEARCH1',s,freshPrice??'NA',scenarioVol??'NA',safe(asof),safe(identity.name||s),eps??'NA',eps!==null?annual.end:'NA',financialCoverage,averageVolume??'NA'];
    await mkdir('data',{recursive:true});
    await writeFile(`data/analysis-research-${requestId}.txt`,header.join('\n')+'\n'+lines.join('\n')+'\n',{flag:'wx'});
    console.log(`NSE research assembled for ${s}${identity.name?' ('+identity.name+')':''}.`);
}
