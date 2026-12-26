import { pathToFileURL } from 'node:url';
import { mkdir, writeFile, rename, readFile } from 'node:fs/promises';
import { makeDossier, importFiling, importTrainingFilings } from './analysis_data.mjs';
import { refreshMacro } from './macro_data.mjs';

const endpoints = {
  live: 'https://mcp.nseindia.in/cmmkt/mcp',
  eod: 'https://mcp.nseindia.in/bhavcopy/cm/mcp',
};
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));
const symbolPattern = /^[A-Z0-9][A-Z0-9&._-]{0,24}$/;

// Parse a Streamable HTTP reply without waiting for a long-lived SSE connection to close.
export async function rpcReply(response, id) {
  if (!response.ok) throw new Error(`HTTP ${response.status} ${response.statusText}`);
  if (id === undefined || response.status === 202 || response.status === 204) return null;
  if (!response.headers.get('content-type')?.includes('text/event-stream')) {
    const message = await response.json();
    if (message.id !== id) throw new Error('Unexpected JSON-RPC response ID');
    return message;
  }
  const reader = response.body.getReader();
  const decoder = new TextDecoder();
  let buffer = '';
  try {
    for (;;) {
      const { value, done } = await reader.read();
      buffer += decoder.decode(value, { stream: !done });
      if (buffer.length > 4_000_000) throw new Error('MCP response too large');
      let boundary;
      while ((boundary = /\r?\n\r?\n/.exec(buffer))) {
        const event = buffer.slice(0, boundary.index);
        buffer = buffer.slice(boundary.index + boundary[0].length);
        const data = event.split(/\r?\n/).filter(line => line.startsWith('data:')).map(line => line.slice(5).trimStart()).join('\n');
        if (!data) continue;
        const message = JSON.parse(data);
        if (message.id === id) return message;
      }
      if (done) throw new Error('MCP stream closed without the requested response');
    }
  } finally { await reader.cancel().catch(() => {}); }
}

export class NseMcp {
  #id = 0;
  #session;
  #protocol = '2025-06-18';
  #lastRequest = 0;
  #catalog;
  constructor(url, transport = fetch) { this.url = url; this.transport = transport; }
  async request(method, params, notification = false) {
    const gap = Date.now() - this.#lastRequest;
    if (gap < 500) await wait(500 - gap);
    const id = notification ? undefined : ++this.#id;
    const headers = { 'Content-Type': 'application/json', Accept: 'application/json, text/event-stream', 'User-Agent': 'LFHFT-Research/1.0' };
    if (this.#session) headers['Mcp-Session-Id'] = this.#session;
    if (method !== 'initialize') headers['MCP-Protocol-Version'] = this.#protocol;
    this.#lastRequest = Date.now();
    const response = await this.transport(this.url, {
      method: 'POST', headers, signal: AbortSignal.timeout(15000), redirect: 'error',
      body: JSON.stringify({ jsonrpc: '2.0', id, method, params }),
    });
    if (method === 'initialize') this.#session = response.headers.get('Mcp-Session-Id');
    const message = await rpcReply(response, id);
    if (message?.error) throw new Error(`MCP ${message.error.code}: ${message.error.message}`);
    return message?.result;
  }
  async connect() {
    const res = await this.request('initialize', { protocolVersion: this.#protocol, capabilities: {}, clientInfo: { name: 'LFHFT Research', version: '1.0.0' } });
    if (!res?.protocolVersion || !res.capabilities?.tools) throw new Error('MCP server did not advertise tools');
    this.#protocol = res.protocolVersion;
    await this.request('notifications/initialized', {}, true);
  }
  async tools() {
    if (this.#catalog) return this.#catalog;
    const result = [];
    let cursor;
    do {
      const page = await this.request('tools/list', cursor ? { cursor } : {});
      if (!Array.isArray(page?.tools)) throw new Error('Invalid tool catalog');
      result.push(...page.tools);
      cursor = page.nextCursor;
      if (result.length > 1000) throw new Error('Unreasonable tool catalog');
    } while (cursor);
    this.#catalog = result;
    return result;
  }
  async call(name, args) {
    const tools = await this.tools();
    const tool = tools.find(item => item.name === name);
    if (!tool) throw new Error(`NSE currently does not advertise ${name}; use nse tools`);
    if (!/^(cm_get_|nse_get_|get_|compare_|moving_average$|search_symbols$|nse_lookup_symbol$)/.test(name) || tool.annotations?.readOnlyHint === false) throw new Error(`${name} is outside the informational research tools`);
    const schema = tool.inputSchema || {};
    for (const field of schema.required || []) if (!(field in args)) throw new Error(`Tool now requires ${field}; inspect nse tools`);
    for (const field of Object.keys(args)) if (!(field in (schema.properties || {}))) throw new Error(`Tool no longer accepts ${field}; inspect nse tools`);
    const result = await this.request('tools/call', { name, arguments: args });
    if (result?.isError) throw new Error('NSE tool reported an error');
    const texts = (result?.content || []).filter(item => item.type === 'text').map(item => item.text);
    if (!texts.length && !result?.structuredContent) throw new Error('NSE returned no data');
    const values = texts.map(text => { try { return JSON.parse(text); } catch { return text; } });
    const data = result.structuredContent ?? (values.length === 1 ? values[0] : values);
    if (data?.error) throw new Error(`NSE tool: ${data.error}`);
    return data;
  }
}

function symbol(value) {
  const normalized = (value || '').toUpperCase();
  if (!symbolPattern.test(normalized)) throw new Error('Provide an exact NSE stock symbol');
  return normalized;
}
function isoDate(value) {
  if (!/^\d{4}-\d{2}-\d{2}$/.test(value || '') || !Number.isFinite(Date.parse(value)) || new Date(value).toISOString().slice(0,10) !== value) throw new Error('Use date YYYY-MM-DD');
  return value;
}
async function research(args) {
  const [action, a, b, c] = args;
  console.log('NSE MCP | Informational research | Intraday data delayed | Source timestamps as returned');
  if (action === 'watch') {
    const symbols = [...new Set(args.slice(1).map(symbol))];
    if (!symbols.length || symbols.length > 20) throw new Error('Supply 1-20 watchlist symbols');
    const client = new NseMcp(endpoints.live);
    await client.connect();
    console.log('SYMBOL           LTP (INR)        CHANGE %        LAST TRADE (IST)');
    for (const ticker of symbols) {
      try {
        const result = await client.call('cm_get_stock_quote', { symbol: ticker });
        const q = result.stock;
        if (!q || q.symbol !== ticker || !Number.isFinite(q.lastTradedPrice)) throw new Error('Quote unavailable');
        console.log(`${ticker.padEnd(16)} ${q.lastTradedPrice.toFixed(2).padStart(10)} ${String(q.perChange ?? 'N/A').padStart(15)}        ${q.latestTimestamp ?? 'Unknown'}`);
      } catch (error) { console.error(`${ticker}: ${error.message}`); process.exitCode = 1; }
    }
    return;
  }
  if (action === 'call') {
    if (!Object.hasOwn(endpoints,a) || !/^[a-zA-Z0-9_]+$/.test(b || '')) throw new Error('Usage: nse call live|eod TOOL; arguments read from data/nse_request.json');
    const params = JSON.parse(await readFile('data/nse_request.json','utf8'));
    if (!params || typeof params !== 'object' || Array.isArray(params)) throw new Error('NSE request arguments must be a JSON object');
    const client = new NseMcp(endpoints[a]);
    await client.connect();
    console.log(JSON.stringify(await client.call(b,params),null,2));
    return;
  }
  if (action === 'tools') {
    let failed = false;
    for (const [name, url] of Object.entries(endpoints)) {
      try {
        const client = new NseMcp(url); await client.connect();
        console.log(`\n${name}: ${url}`);
        for (const tool of await client.tools()) console.log(`${tool.name} ${JSON.stringify(tool.inputSchema)}`);
      } catch (error) { failed = true; console.error(`${name}: ${error.message} ${error.cause?.code || ''}`); }
    }
    if (failed) process.exitCode = 1;
    return;
  }
  let endpoint = 'eod', tool, params;
  if (action === 'quote') { endpoint = 'live'; tool = 'cm_get_stock_quote'; params = { symbol: symbol(a) }; }
  else if (action === 'history') {
    const months = Number(b ?? 3);
    if (!Number.isInteger(months) || months < 1 || months > 3) throw new Error('Usage: nse history SYMBOL MONTHS [YYYY-MM-DD], months 1-3');
    tool = 'get_stock_history'; params = { symbol: symbol(a), months, endDate: c ? isoDate(c) : 'today' };
  } else if (action === 'breadth') { tool = 'get_market_breadth'; params = { date: a ? isoDate(a) : 'today' }; }
  else if (action === 'index') { endpoint = 'live'; tool = 'cm_get_index_quote'; params = { indexName: args.slice(1).join(' ') || 'NIFTY 50' }; }
  else if (action === 'movers') { endpoint = 'live'; tool = 'nse_get_market_movers'; params = { indexName: a || '', limit: 10 }; }
  else if (action === 'actions') { tool = 'get_corporate_actions'; params = { symbol: symbol(a), fromDate: '', toDate: '' }; }
  else if (action === 'search') { tool = 'search_symbols'; params = { query: a || '' }; }
  else if (action === 'status') { endpoint = 'live'; tool = 'cm_get_allstocks_status'; params = {}; }
  else throw new Error('NSE commands: tools, quote, history, breadth, movers, actions, search, status');
  const client = new NseMcp(endpoints[endpoint]);
  await client.connect();
  console.log(JSON.stringify(await client.call(tool, params), null, 2));
}

const numeric = (value, decimals=2) => Number.isFinite(value) ? value.toLocaleString('en-IN',{minimumFractionDigits:decimals,maximumFractionDigits:decimals}) : '--';
const change = value => Number.isFinite(value) ? `${value > 0 ? '+' : ''}${numeric(value)}%` : '--';
const clean = value => String(value ?? '--').replace(/[\x00-\x1f\x7f]/g,' ');

export async function marketOverview(watchlist, clients = { live:new NseMcp(endpoints.live), eod:new NseMcp(endpoints.eod) }) {
  const symbols = [...new Set(watchlist.map(symbol))];
  if (!symbols.length || symbols.length > 20) throw new Error('Supply 1-20 watchlist symbols');
  const data = { wrap:null, mood:null, quotes:[], comparisons:[], errors:[] };
  async function fetchSection(client, name, params, assign) {
    try { assign(await client.call(name,params)); }
    catch (error) { data.errors.push(`${name}: ${error.message}`); }
  }
  try {
    await clients.live.connect();
    await fetchSection(clients.live,'cm_get_market_wrap',{},value => {data.wrap=value;});
  } catch (error) { data.errors.push(`Live market: ${error.message}`); }
  try {
    await clients.eod.connect();
    await fetchSection(clients.eod,'get_market_mood',{date:'today'},value=>{data.mood=value;});
    await fetchSection(clients.eod,'get_bulk_quote',{symbols},value=>{data.quotes=Array.isArray(value.quotes)?value.quotes:[];});
    for (let start=0;start<symbols.length;start+=10) {
      await fetchSection(clients.eod,'compare_stocks',{symbols:symbols.slice(start,start+10),months:3},value=>{
        if (Array.isArray(value.stocks)) data.comparisons.push(...value.stocks.map(stock=>({...stock,fromDate:value.from_date,toDate:value.to_date})));
      });
    }
  } catch (error) { data.errors.push(`Bhavcopy: ${error.message}`); }
  return { symbols,...data };
}

function printMarket(data) {
  console.log('\n  NSE INDIA | MARKET OVERVIEW | Informational research\n');
  const {wrap,mood,quotes,comparisons,symbols,errors}=data;
  if (wrap) {
    console.log(`Index snapshot: ${clean(wrap.nseTimestamp)} IST | ${wrap.final?'SESSION CLOSE':'INTRADAY / DELAYED'}`);
    console.log('INDEX                         LEVEL          CHANGE');
    for (const row of [wrap.benchmark,...(wrap.keyBenchmarks||[]),wrap.vix].filter(Boolean)) {
      console.log(`${clean(row.name).padEnd(27)} ${numeric(row.last).padStart(11)} ${change(row.percChange).padStart(13)}`);
    }
    const breadth=wrap.stocks;
    if (breadth) console.log(`\nMainboard stocks: ${numeric(breadth.advanced,0)} advanced | ${numeric(breadth.declined,0)} declined | ${numeric(breadth.unchanged,0)} flat`);
    for (const [label,rows] of [['Nifty gainers',wrap.niftyMovers?.gainers],['Nifty losers',wrap.niftyMovers?.losers],['Sector gainers',wrap.sectoral?.gainers],['Sector losers',wrap.sectoral?.losers]]) {
      if (Array.isArray(rows) && rows.length) console.log(`${label.padEnd(15)} ${rows.map(row=>`${clean(row.symbol||row.name)} ${change(row.percChange)}`).join(' | ')}`);
    }
  }
  if (mood) {
    console.log(`\nBhavcopy market context: ${clean(mood.date)} (latest completed session)`);
    if (mood.stock_breadth) console.log(`Stock breadth: ${numeric(mood.stock_breadth.up_pct,1)}% rising | ${clean(mood.stock_breadth.reading)}`);
    if (mood.india_vix) console.log(`India VIX: ${numeric(mood.india_vix.level)} | 1-month change ${change(mood.india_vix.vs_1m_ago?.change_pct)} | historical percentile ${numeric(mood.india_vix.range?.percentile,1)}`);
  }
  console.log('\nWATCHLIST | BHAVCOPY DAILY CLOSES | HISTORICAL 3-MONTH STATS');
  console.log('SYMBOL              CLOSE INR       DAY %      3M RETURN       3M MAX DD        CLOSE DATE');
  for (const ticker of symbols) {
    const q=quotes.find(row=>row.symbol===ticker), c=comparisons.find(row=>row.symbol===ticker);
    console.log(`${ticker.padEnd(17)} ${numeric(q?.close).padStart(12)} ${change(q?.pct_change).padStart(11)} ${change(c?.return_pct).padStart(14)} ${change(c?.max_drawdown).padStart(15)} ${clean(q?.date).padStart(17)}`);
  }
  for (const error of errors) console.error(`[UNAVAILABLE] ${clean(error)}`);
  if (errors.length) process.exitCode=1;
}

const positive = /\b(beat|beats|growth|upgrade|upgraded|rally|raises|gains|surge|record)\b/gi;
const negative = /\b(miss|misses|downgrade|downgraded|cuts|falls|plunge|loss|fraud|lawsuit|warning|decline|slump|weak)\b/gi;
function decodeXml(value = '') {
  return value.replace(/<!\[CDATA\[([\s\S]*?)\]\]>/g, '$1').replace(/<[^>]+>/g, '')
    .replace(/&(#x[0-9a-f]+|#\d+|amp|lt|gt|quot|apos);/gi, (_, entity) => {
      if (entity[0] === '#') { const code = entity[1].toLowerCase() === 'x' ? parseInt(entity.slice(2), 16) : Number(entity.slice(1)); return code <= 0x10ffff ? String.fromCodePoint(code) : ''; }
      return ({ amp: '&', lt: '<', gt: '>', quot: '"', apos: "'" })[entity] || '';
    }).replace(/[\x00-\x1F\x7F]/g,' ').trim();
}
async function fetchHeadlines(ticker,companyName) {
  const s = symbol(ticker);
  const aliases = { RELIANCE:['Reliance Industries','Reliance'], INFY:['Infosys'], TCS:['Tata Consultancy Services'], HDFCBANK:['HDFC Bank'], ICICIBANK:['ICICI Bank'], SBIN:['State Bank of India','SBI'] };
  const issuerNames=[...(aliases[s]||[]),...(companyName?[companyName.replace(/\s+(limited|ltd\.?)\s*$/i,'')]:[])];
  const names = [s,...issuerNames];
  const url = new URL('https://news.google.com/rss/search');
  url.search = new URLSearchParams({ q: `(${names.map(name=>`"${name}"`).join(' OR ')}) India stock when:7d`, hl: 'en-IN', gl: 'IN', ceid: 'IN:en' });
  const response = await fetch(url, { signal: AbortSignal.timeout(15000) });
  if (!response.ok) throw new Error(`News search HTTP ${response.status}`);
  const body = await response.text();
  const items = [...body.matchAll(/<item>([\s\S]*?)<\/item>/g)];
  const results=[];
  for (const [, item] of items) {
    const get = tag => decodeXml(item.match(new RegExp(`<${tag}(?: [^>]*)?>([\\s\\S]*?)<\\/${tag}>`))?.[1]);
    const title = get('title');
    const tickerMatch=new RegExp(`(?:^|[^A-Z0-9])${s.replace(/[.*+?^${}()|[\]\\]/g,'\\$&')}(?:$|[^A-Z0-9])`,'i').test(title);
    const issuerMatch=issuerNames.some(name=>title.toLowerCase().includes(name.toLowerCase()));
    if(!issuerMatch&&!(tickerMatch&&(!issuerNames.length||/\b(NSE|BSE|India|Indian)\b/i.test(title))))continue;
    const tone = (title.match(positive)?.length || 0) - (title.match(negative)?.length || 0);
    results.push({title,source:get('source'),published:get('pubDate'),link:get('link'),tone:tone>0?'POSITIVE':tone<0?'NEGATIVE':'NEUTRAL'});
    if (results.length >= 15) break;
  }
  return results;
}
async function headlines(ticker) {
  const s=symbol(ticker),items=await fetchHeadlines(s);
  console.log(`${s} | Recent public headlines | Keyword tone is an exploratory heuristic`);
  for(const item of items)console.log(`\n${item.published} | ${item.source} | ${item.tone}\n${item.title}\n${item.link}`);
  if(!items.length)console.log('No matching headlines returned.');
}

export async function syncFeed(tickers, transport = fetch, directory = 'data') {
  const symbols = [...new Set(tickers.map(symbol))];
  if (!symbols.length || symbols.length > 20) throw new Error('Provide 1-20 watchlist symbols');
  if (!process.env.LFHFT_FEED_URL) throw new Error('Set LFHFT_FEED_URL to an entitled normalized market-data endpoint');
  const url = new URL(process.env.LFHFT_FEED_URL);
  if (url.protocol !== 'https:' || url.username || url.password) throw new Error('Feed URL must use HTTPS with no embedded credentials');
  url.searchParams.set('symbols',symbols.join(','));
  const headers = { Accept:'application/json' };
  if (process.env.LFHFT_FEED_TOKEN) headers.Authorization = `Bearer ${process.env.LFHFT_FEED_TOKEN}`;
  const response = await transport(url,{headers,redirect:'error',signal:AbortSignal.timeout(15000)});
  if (!response.ok) throw new Error(`Market-data endpoint HTTP ${response.status}`);
  const data = await response.json();
  const session = isoDate(data.session), previous = isoDate(data.previousSession);
  const epoch = Number(data.snapshotEpoch);
  if (previous >= session || !Number.isSafeInteger(epoch)) throw new Error('Invalid market snapshot metadata');
  if (!Array.isArray(data.bars) || !Array.isArray(data.quotes) || data.bars.length > 60000 || data.quotes.length > 100) throw new Error('Invalid market snapshot arrays');
  const bars = ['symbol,date,open,high,low,close,volume'];
  const quotes = [`${session} ${previous} ${epoch}`];
  for (const item of data.bars) {
    const s = symbol(item.symbol), date = isoDate(item.date);
    if (!symbols.includes(s)) continue;
    const values = [item.open,item.high,item.low,item.close,item.volume];
    if (date > previous || !values.every(Number.isFinite) || item.low <= 0 || item.low > Math.min(item.open,item.close) || item.high < Math.max(item.open,item.close) || item.volume < 0) throw new Error(`Invalid completed daily candle: ${s}`);
    bars.push([s,date,...values].join(','));
  }
  for (const item of data.quotes) {
    const s = symbol(item.symbol);
    if (!symbols.includes(s)) continue;
    const values = [item.bid,item.ask,item.mark];
    if (!values.every(Number.isFinite) || !(item.bid > 0 && item.ask >= item.bid && item.mark > 0) || ![item.epoch,item.bidSize,item.askSize].every(Number.isSafeInteger) || item.bidSize <= 0 || item.askSize <= 0) throw new Error(`Invalid quote/depth: ${s}`);
    quotes.push([s,...values,item.epoch,item.bidSize,item.askSize].join(' '));
  }
  if (quotes.length !== symbols.length+1 || bars.length < 2) throw new Error('Incomplete watchlist snapshot');
  await mkdir(directory,{recursive:true});
  await writeFile(`${directory}/feed_bars.tmp`,bars.join('\n')+'\n');
  await rename(`${directory}/feed_bars.tmp`,`${directory}/feed_bars.csv`);
  await writeFile(`${directory}/feed_quotes.tmp`,quotes.join('\n')+'\n');
  await rename(`${directory}/feed_quotes.tmp`,`${directory}/feed_quotes.csv`);
  console.log(`[FEED] ${symbols.length} snapshots | ${session} | daily bars through ${previous}`);
}

async function brief(ticker) {
  const s = symbol(ticker);
  console.log(`\n${s} | NSE RESEARCH BRIEF | Informational use`);
  const live = new NseMcp(endpoints.live);
  const eod = new NseMcp(endpoints.eod);
  const groups = [
    [live, [['QUOTE','cm_get_stock_quote',{symbol:s}]]],
    [eod, [
      ['MARKET BREADTH','get_market_breadth',{date:'today'}],
      ['50-SESSION MOVING AVERAGE','moving_average',{symbol:s,days:50}],
      ['52-WEEK RANGE','get_52_week_high_low',{symbol:s}],
      ['RECENT VOLUME','get_volume_analysis',{symbol:s,days:20}],
      ['CORPORATE ACTIONS','get_corporate_actions',{symbol:s,fromDate:'',toDate:''}],
    ]],
  ];
  for (const [client, queries] of groups) {
    try { await client.connect(); } catch (error) { console.error(`${client.url}: ${error.message}`); process.exitCode = 1; continue; }
    for (const [label,name,params] of queries) {
      try { console.log(`\n${label}\n${JSON.stringify(await client.call(name,params),null,2)}`); }
      catch (error) { console.error(`${label}: ${error.message}`); process.exitCode = 1; }
    }
  }
  try { await headlines(s); } catch (error) { console.error(`HEADLINES: ${error.message}`); process.exitCode = 1; }
}

async function main() {
  const [command, ...args] = process.argv.slice(2);
  if (command === 'nse') await research(args);
  else if (command === 'market') printMarket(await marketOverview(args));
  else if (command === 'news') await headlines(args[0]);
  else if (command === 'research') await brief(args[0]);
  else if (command === 'analysis-data') {
    const id=args[0];
    if(!/^[0-9-]{5,80}$/.test(id||''))throw new Error('Invalid analysis request ID');
    const request=`data/analysis-request-${id}.txt`;
    const [query,duration]= (await readFile(request,'utf8')).split(/\r?\n/);
    await makeDossier(query,duration,id,{live:new NseMcp(endpoints.live),eod:new NseMcp(endpoints.eod)},fetchHeadlines);
  }
  else if (command === 'filing-import') await importFiling(symbol(args[0]),args[1]);
  else if (command === 'macro-refresh') await refreshMacro();
  else if (command === 'ml-filings') await importTrainingFilings(args[0]);
  else if (command === 'feed') await syncFeed(args);
  else throw new Error('Use market, nse, research or news');
}
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) main().catch(error => { console.error(`Data adapter: ${error.message}${error.cause?.code ? ` (${error.cause.code})` : ''}`); process.exitCode = 1; });
