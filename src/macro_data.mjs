import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { mkdir, readFile, writeFile, rename, stat, unlink } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';

const execute = promisify(execFile);
const header = 'symbol,available_date,factor,value\n';
const day = 86400000;
const iso = time => new Date(time).toISOString().slice(0,10);
const shift = (date, days) => iso(Date.parse(date)+days*day);
const today = () => iso(Date.now()+330*60000);
const urls = {
  bis:'https://data.bis.org/static/bulk/WS_CBPOL_csv_col.zip',
  commodities:'https://thedocs.worldbank.org/en/doc/74e8be41ceb20fa0da750cda2f6b9e4e-0050012026/related/CMO-Historical-Data-Monthly.xlsx',
  fx:'https://fred.stlouisfed.org/graph/fredgraph.csv?id=DEXINUS&cosd=1999-01-01'
};
const calendars = [
  {name:'rbi_meeting_30d', published:'2025-03-26', dates:['2025-04-09','2025-06-06','2025-08-07','2025-10-01','2025-12-05','2026-02-06']},
  {name:'rbi_meeting_30d', published:'2026-03-23', dates:['2026-04-08','2026-06-05','2026-08-05','2026-10-07','2026-12-04','2027-02-05']},
  {name:'fed_meeting_30d', published:'2024-08-09', dates:['2025-01-29','2025-03-19','2025-05-07','2025-06-18','2025-07-30','2025-09-17','2025-10-29','2025-12-10','2026-01-28','2026-03-18','2026-04-29','2026-06-17','2026-07-29','2026-09-16','2026-10-28','2026-12-09','2027-01-27']}
];
export function calendarRows() {
  const rows=[];
  for (const {name,published,dates} of calendars) {
    for(let date=shift(published,1)> '2025-01-01'?shift(published,1):'2025-01-01';date<=dates.at(-1);date=shift(date,1)) {
      // A schedule is known only after its announcement. No extrapolation after its last meeting.
      const next=dates.find(d=>d>=date);
      rows.push(`GLOBAL,${date},${name},${Date.parse(next)-Date.parse(date)<=30*day?1:0}`);
    }
  }
  return rows.join('\n')+'\n';
}
export function fxRows(raw) {
  const lines=raw.trim().split(/\r?\n/);
  if(lines.shift()!=='observation_date,DEXINUS')throw new Error('Unexpected FRED series header');
  return lines.flatMap(line=>{
    const [date,value]=line.split(',');
    return /^\d{4}-\d{2}-\d{2}$/.test(date)&&value&&Number(value)>0?[`GLOBAL,${shift(date,7)},usd_inr,${Number(value)}`]:[];
  }).join('\n')+'\n';
}
async function download(url) {
  const response=await fetch(url,{signal:AbortSignal.timeout(35000)});
  if(!response.ok)throw new Error(`HTTP ${response.status}`);
  const buffer=Buffer.from(await response.arrayBuffer());
  if(buffer.length<100||buffer.length>12000000)throw new Error('Source size outside limits');
  return buffer;
}
async function unpack(kind,buffer,directory) {
  const path=`${directory}/ml_macro_${kind}.tmp`;
  await writeFile(path,buffer);
  try {
    const script=fileURLToPath(new URL('./macro_unpack.ps1',import.meta.url));
    const {stdout}=await execute('powershell.exe',['-NoProfile','-ExecutionPolicy','Bypass','-File',script,'-Kind',kind,'-Path',path],{timeout:120000,maxBuffer:4000000});
    return stdout.replace(/\r\n/g,'\n');
  } finally {await unlink(path).catch(()=>{});}
}
async function publish(path,rows,min) {
  const records=rows.trim().split('\n');
  if(records.length<min)throw new Error('Source returned too few observations');
  const seen=new Set();
  for(const r of records) {
    const [symbol,date,name,value,...extra]=r.split(',');
    const key=`${date},${name}`;
    if(symbol!=='GLOBAL'||!/^\d{4}-\d{2}-\d{2}$/.test(date)||!/^\w+$/.test(name)||!value||!Number.isFinite(Number(value))||extra.length||seen.has(key))throw new Error('Invalid or duplicate macro observation');
    seen.add(key);
  }
  await writeFile(path+'.tmp',header+records.join('\n')+'\n');
  await rename(path+'.tmp',path);
}
export async function refreshMacro(directory='data') {
  await mkdir(directory,{recursive:true});
  const sources=[['bis',1000,async()=>unpack('bis',await download(urls.bis),directory)],['commodities',100,async()=>unpack('worldbank',await download(urls.commodities),directory)],['fx',1000,async()=>fxRows((await download(urls.fx)).toString('utf8'))]];
  const statuses=await Promise.all(sources.map(async ([key,min,get])=>{
    const path=`${directory}/ml_macro_${key}.csv`;
    try {
      if(Date.now()-(await stat(path).catch(()=>({mtimeMs:0}))).mtimeMs<day&&(await readFile(path,'utf8')).startsWith(header))return `${key}: cached today`;
      await publish(path,await get(),min);
      return `${key}: refreshed`;
    }catch(error){return `${key}: ${error.message}; ${(await stat(path).catch(()=>null))?'using previous cache':'unavailable'}`;}
  }));
  await publish(`${directory}/ml_macro_events.csv`,calendarRows(),100);
  // BIS India series can lag a policy decision. Retain the verified RBI release
  // through its checked date only; later observations must come from fresh data.
  const rbiDecision=[];
  for(let date='2026-12-05';date<='2026-12-26';date=shift(date,1))rbiDecision.push(`GLOBAL,${date},repo_rate,6`);
  await publish(`${directory}/ml_macro_rbi.csv`,rbiDecision.join('\n'),20);
  statuses.push('Meeting calendar: dated official announcements through January/February 2027; tentative schedules.');
  statuses.push('RBI repo supplement: December 4, 2026 MPC resolution, verified December 26 (https://www.rbi.org.in/scriptS/BS_PressReleaseDisplay.aspx?prid=64116).');
  statuses.push(`Updated ${today()}. BIS central bank policy rates (data.bis.org), World Bank Pink Sheet, Federal Reserve H.10 via FRED. Revised historical series with conservative availability lags (7 days daily, 45 days monthly), not original vintages.`);
  await writeFile(`${directory}/ml_macro_meta.txt`,statuses.join('\n')+'\n');
  for(const message of statuses) console.log(`[MACRO] ${message}`);
}
