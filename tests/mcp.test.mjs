import test from 'node:test';
import assert from 'node:assert/strict';
import { NseMcp, rpcReply, syncFeed, marketOverview } from '../src/bridge.mjs';
import { readFile, mkdtemp, mkdir } from 'node:fs/promises';

test('MCP initializes, keeps session, discovers tools and parses SSE quote', async () => {
  const requests = [];
  const transport = async (url, request) => {
    const body = JSON.parse(request.body);
    requests.push(body.method);
    assert.equal(request.headers.Accept, 'application/json, text/event-stream');
    if (body.method === 'initialize') return Response.json({ jsonrpc: '2.0', id: body.id, result: { protocolVersion: '2025-06-18', capabilities: { tools: {} } } }, { headers: { 'Mcp-Session-Id': 'session-fixture' } });
    assert.equal(request.headers['Mcp-Session-Id'], 'session-fixture');
    if (body.method === 'notifications/initialized') return new Response(null, { status: 202 });
    if (body.method === 'tools/list') return Response.json({ id: body.id, result: { tools: [{ name: 'cm_get_stock_quote', inputSchema: { required: ['symbol'], properties: { symbol: { type: 'string' } } } }, {name:'force_gc',inputSchema:{properties:{}}}] } });
    assert.deepEqual(body.params.arguments, { symbol: 'TCS' });
    return new Response(`event: message\r\ndata: ${JSON.stringify({ id: body.id, result: { content: [{ type: 'text', text: '{"stock":{"symbol":"TCS","lastTradedPrice":123}}' }] } })}\r\n\r\n`, { headers: { 'Content-Type': 'text/event-stream' } });
  };
  const client = new NseMcp('https://example.invalid',transport);
  await client.connect();
  assert.equal((await client.call('cm_get_stock_quote',{symbol:'TCS'})).stock.lastTradedPrice,123);
  await assert.rejects(client.call('cm_get_stock_quote',{}),/requires symbol/);
  await assert.rejects(client.call('force_gc',{}),/outside the informational/);
  assert.deepEqual(requests,['initialize','notifications/initialized','tools/list','tools/call']);
});

test('Market overview retains EOD watchlist data when delayed market wrap is unavailable', async () => {
  const calls=[];
  const live={connect:async()=>{},call:async()=>{throw new Error('snapshot unavailable');}};
  const eod={connect:async()=>{},call:async(name,args)=>{
    calls.push([name,args]);
    if (name==='get_market_mood') return {date:'2026-12-24',stock_breadth:{up_pct:36.8}};
    if (name==='get_bulk_quote') return {quotes:args.symbols.map(symbol=>({symbol,close:100,date:'2026-12-24'}))};
    if (name==='compare_stocks') return {stocks:args.symbols.map(symbol=>({symbol,return_pct:2,max_drawdown:1}))};
  }};
  const snapshot=await marketOverview(['TCS','INFY','TCS'],{live,eod});
  assert.deepEqual(snapshot.symbols,['TCS','INFY']);
  assert.equal(snapshot.wrap,null);
  assert.equal(snapshot.errors.length,1);
  assert.equal(snapshot.quotes.length,2);
  assert.equal(snapshot.comparisons.length,2);
  assert.deepEqual(calls.map(([name])=>name),['get_market_mood','get_bulk_quote','compare_stocks']);
});

test('MCP rejects response with wrong id and HTTP failures', async () => {
  await assert.rejects(rpcReply(Response.json({ id: 2, result: {} }),1),/response ID/);
  await assert.rejects(rpcReply(new Response('unavailable',{status:503}),1),/503/);
});

test('Authorized feed adapter normalizes completed bars and source timestamps', async () => {
  await mkdir('build',{recursive:true});
  const output = await mkdtemp('build/feed-fixture-');
  const prior = process.env.LFHFT_FEED_URL;
  process.env.LFHFT_FEED_URL = 'https://example.invalid/snapshot';
  try {
    const fixture = { session:'2026-12-24', previousSession:'2026-12-23', snapshotEpoch:1798084800,
      bars:[{symbol:'TCS',date:'2026-12-23',open:99,high:102,low:98,close:100,volume:100000}],
      quotes:[{symbol:'TCS',bid:100,ask:100.05,mark:100.02,epoch:1798084800,bidSize:1000,askSize:1200}] };
    await syncFeed(['TCS'],async url => {
      assert.equal(url.searchParams.get('symbols'),'TCS');
      return Response.json(fixture);
    },output);
    assert.match(await readFile(`${output}/feed_bars.csv`,'utf8'),/TCS,2026-12-23,99,102,98,100,100000/);
    assert.match(await readFile(`${output}/feed_quotes.csv`,'utf8'),/TCS 100 100.05 100.02 1798084800 1000 1200/);
    fixture.bars[0].date = fixture.session;
    await assert.rejects(syncFeed(['TCS'],async()=>Response.json(fixture),output),/completed daily candle/);
  } finally {
    if (prior === undefined) delete process.env.LFHFT_FEED_URL; else process.env.LFHFT_FEED_URL=prior;
  }
});
