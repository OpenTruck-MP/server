// The admin page (GET /, docs/04 "Admin"): one HTML file with its CSS and JS, talking to /api/* (api.cpp) with the admin
// token kept in the browser. MSVC caps one string literal at ~16 KB, so the page is a few raw strings joined at runtime.
#include "../server.h"

static const char *const g_page_parts[] = {
// ---- head + CSS ----
R"P(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>opentruck admin</title>
<style>
:root{color-scheme:light dark;--bg:#f4f4f1;--fg:#1d1d1b;--mut:#6b6b66;--line:#dcdcd5;--card:#fff;--card2:#fafaf7;--acc:#b4441c;
--ok:#2f7d3a;--warn:#a56a00;--bad:#b4231c;--info:#2a5fa8;--map:#eceae3;--mapline:#d6d3c8}
@media (prefers-color-scheme:dark){:root{--bg:#141413;--fg:#ececea;--mut:#9a9a94;--line:#2e2e2b;--card:#1d1d1b;--card2:#232321;
--acc:#e0774f;--ok:#6cc27a;--warn:#e0b04f;--bad:#f07a6f;--info:#7fa9e8;--map:#181816;--mapline:#2a2a27}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
main{max-width:1400px;margin:0 auto;padding:16px}
h1{font-size:19px;margin:0}h2{font-size:15px;margin:22px 0 8px}h3{font-size:13px;margin:0 0 6px;color:var(--mut);font-weight:600}
.mut{color:var(--mut)}.n{font-variant-numeric:tabular-nums}.mono{font-family:ui-monospace,Consolas,monospace;font-size:12.5px}
.top{display:flex;justify-content:space-between;align-items:flex-start;gap:12px;flex-wrap:wrap}
.wrap{overflow-x:auto;border:1px solid var(--line);border-radius:8px;background:var(--card)}
table{width:100%;border-collapse:collapse}
th,td{text-align:left;padding:6px 10px;border-bottom:1px solid var(--line);white-space:nowrap;vertical-align:top}
tr:last-child td{border-bottom:0}th{font-weight:600;color:var(--mut);font-size:12px;position:sticky;top:0;background:var(--card)}
tr.sel td{background:var(--card2)}tr.click{cursor:pointer}
button,input,select{font:inherit;padding:4px 10px;border:1px solid var(--line);background:var(--card);color:var(--fg);border-radius:5px}
input[type=color]{padding:0 2px;height:28px;width:44px}
button{cursor:pointer}button:hover{border-color:var(--mut)}button.d{border-color:var(--acc);color:var(--acc)}
button.p{background:var(--acc);border-color:var(--acc);color:#fff}
.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
.chips{display:grid;grid-template-columns:repeat(auto-fill,minmax(150px,1fr));gap:8px;margin-top:14px}
.chip{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:8px 12px}
.chip b{display:block;font-size:17px;font-variant-numeric:tabular-nums}.chip span{font-size:12px;color:var(--mut)}
.tabs{display:flex;gap:2px;margin:18px 0 12px;border-bottom:1px solid var(--line);overflow-x:auto}
.tabs a{padding:8px 14px;color:var(--mut);text-decoration:none;border-bottom:2px solid transparent;white-space:nowrap}
.tabs a.on{color:var(--fg);border-color:var(--acc)}.tabs a .cnt{font-size:11px;margin-left:4px;color:var(--mut)}
.tab{display:none}.tab.on{display:block}
.badge{display:inline-block;font-size:11px;padding:1px 6px;border-radius:9px;border:1px solid currentColor;margin-right:4px;line-height:1.5}
.b-ok{color:var(--ok)}.b-warn{color:var(--warn)}.b-bad{color:var(--bad)}.b-info{color:var(--info)}.b-mut{color:var(--mut)}
.dot{display:inline-block;width:9px;height:9px;border-radius:50%;margin-right:6px;vertical-align:baseline}
.grid2{display:grid;grid-template-columns:minmax(0,3fr) minmax(280px,1fr);gap:14px}
.cards{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:12px}
.card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:12px}
.card code{font-size:12.5px}.card p{margin:2px 0 8px;font-size:12.5px;color:var(--mut)}
.card .row{margin-top:6px}.card input:not([type=color]){min-width:0;flex:1 1 90px}
#map{width:100%;height:560px;display:block;border-radius:8px;border:1px solid var(--line);background:var(--map);cursor:grab;touch-action:none}
#map.drag{cursor:grabbing}
.log{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:8px 10px;height:560px;overflow:auto;white-space:pre-wrap;word-break:break-word}
.log div{padding:1px 0}.log .t{color:var(--mut);margin-right:8px}
.log .e{color:var(--bad)}.log .w{color:var(--warn)}.log .c{color:var(--info)}
.out{background:var(--card2);border:1px solid var(--line);border-radius:8px;padding:8px 10px;max-height:220px;overflow:auto;white-space:pre-wrap;margin-bottom:12px}
.kv{display:grid;grid-template-columns:max-content 1fr;gap:2px 14px;font-size:13px}.kv dt{color:var(--mut)}.kv dd{margin:0}
.bar{display:inline-block;width:60px;height:7px;background:var(--line);border-radius:4px;overflow:hidden;vertical-align:middle}
.bar i{display:block;height:100%;background:var(--acc)}
.sw{display:inline-block;width:12px;height:12px;border-radius:3px;vertical-align:middle;margin-right:5px;border:1px solid var(--line)}
#err{color:var(--bad)}#tokbox{display:flex;gap:8px;align-items:center}
.legend{font-size:12px;color:var(--mut);margin-top:6px}
@media (max-width:900px){.grid2{grid-template-columns:1fr}#map{height:420px}.log{height:420px}}
</style></head><body><main>
)P",
// ---- body ----
R"P(<div class="top"><div><h1 id="title">opentruck server</h1><div class="mut" id="sub">&nbsp;</div></div>
<div id="tokbox"><label class="mut" for="tok">Admin token</label><input id="tok" type="password" size="30" autocomplete="off"><span id="err"></span></div></div>
<div class="chips" id="chips"></div>
<nav class="tabs" id="tabs">
<a href="#overview" data-t="overview">Overview</a><a href="#players" data-t="players">Players<span class="cnt" id="c-players"></span></a>
<a href="#chat" data-t="chat">Chat</a><a href="#console" data-t="console">Console</a><a href="#commands" data-t="commands">Commands</a>
<a href="#moderation" data-t="moderation">Moderation<span class="cnt" id="c-mod"></span></a><a href="#world" data-t="world">World</a>
<a href="#plugins" data-t="plugins">Plugins<span class="cnt" id="c-plugins"></span></a><a href="#sessions" data-t="sessions">Sessions</a></nav>

<section class="tab" id="t-overview"><div class="grid2"><div>
<canvas id="map"></canvas>
<div class="row legend"><label><input type="checkbox" id="m-cities" checked> Cities</label><label><input type="checkbox" id="m-labels" checked> City names</label>
<label><input type="checkbox" id="m-props"> Props</label><label><input type="checkbox" id="m-names" checked> Player names</label>
<label>Follow <select id="m-follow"><option value="">nobody</option></select></label><button id="m-fit">Fit all players</button><button id="m-world">Whole map</button>
<span id="m-info"></span></div></div>
<div><h3>Online</h3><div class="wrap"><table><tbody id="ov-pl"></tbody></table></div>
<div id="ov-detail" style="margin-top:12px"></div>
<h3 style="margin-top:14px">Recent chat</h3><div class="log mono" id="ov-chat" style="height:200px"></div></div></div></section>

<section class="tab" id="t-players"><div class="wrap"><table><thead><tr><th>ID</th><th>Name</th><th>Truck</th><th>Speed</th><th>Drive</th><th>Heading</th><th>Near</th>
<th>Status</th><th>Online</th><th>Heard</th><th>States/s</th><th></th></tr></thead><tbody id="pl"></tbody></table></div>
<div id="pl-detail" style="margin-top:12px"></div></section>

<section class="tab" id="t-chat"><div class="log mono" id="chatlog"></div>
<div class="row" style="margin-top:8px"><input id="say" placeholder="Announce to everyone (server message)" style="flex:1" maxlength="200"><button class="p" id="saybtn">Send</button></div></section>

<section class="tab" id="t-console"><div class="row" style="margin-bottom:8px"><input id="logf" placeholder="Filter log lines" style="flex:1">
<label><input type="checkbox" id="logscroll" checked> Follow</label><button id="logclear">Clear view</button></div>
<div class="log mono" id="log"></div>
<div class="row" style="margin-top:8px"><input id="cmd" class="mono" placeholder="Server command, as in server_cmd.txt (Enter runs it; Up/Down for history). Try: players, bans, roles, plugin list" style="flex:1" autocomplete="off"><button class="p" id="cmdbtn">Run</button></div></section>

<section class="tab" id="t-commands"><p class="mut">Every server command (the same lines server_cmd.txt takes). Output shows below and in the Console.</p>
<div class="out mono" id="cmdout">No command run yet.</div><div id="cmdcards"></div></section>

<section class="tab" id="t-moderation"><h2>Reports <span class="mut" id="repcount"></span></h2>
<div class="wrap"><table><thead><tr><th>#</th><th>When</th><th>Player</th><th>What happened</th><th>From</th><th>Near</th><th></th></tr></thead><tbody id="rpl"></tbody></table></div>
<label class="legend"><input type="checkbox" id="repall"> Show closed ones</label>
<h2>Bans</h2>
<div class="row" style="margin-bottom:8px"><select id="bk"><option value="ip">IP</option><option value="name">Name</option><option value="key">Key</option></select>
<input id="bv" placeholder="1.2.3.4, player name or key id"><input id="bd" placeholder="Time: 12h, 7d, perm" size="16" title="30m, 12h, 7d, 2w or perm. Empty: 7 days for an IP, else permanent"><input id="br" placeholder="Reason (shown to the player)" size="32"><button class="d" id="bb">Ban</button></div>
<div class="wrap"><table><thead><tr><th>#</th><th>IP</th><th>Name</th><th>Key</th><th>Reason</th><th>Since</th><th>Ends</th><th></th></tr></thead><tbody id="bl"></tbody></table></div>
<h2>Chat mutes</h2><div class="wrap"><table><thead><tr><th>Name</th><th>Key / IP</th><th>Left</th><th></th></tr></thead><tbody id="ml"></tbody></table></div>
<h2>Roles</h2><div class="wrap"><table><thead><tr><th>Role</th><th>Colour</th><th>Name colour</th><th>Players</th><th>May</th><th></th></tr></thead><tbody id="rl"></tbody></table></div>
<h2>Players with roles</h2><div class="wrap"><table><thead><tr><th>Key</th><th>Role</th><th>Last name</th><th>Online</th><th></th></tr></thead><tbody id="rm"></tbody></table></div>
<h2>Mod log</h2><div class="row" style="margin-bottom:8px"><input id="modf" placeholder="Filter by player, key, action or who did it" style="flex:1"></div>
<div class="wrap" style="max-height:480px"><table><thead><tr><th>When</th><th>What</th><th>Player</th><th>Key / IP</th><th>Details</th><th>By</th></tr></thead><tbody id="modl"></tbody></table></div></section>

<section class="tab" id="t-world"><div class="cards" id="worldcards"></div>
<h2>Jobs <span class="mut" id="jobcount"></span></h2><div class="wrap"><table><thead><tr><th>ID</th><th>Job</th><th>Hours</th><th>Urgency</th><th>Owner</th><th></th></tr></thead><tbody id="jl"></tbody></table></div>
<h2>Zones <span class="mut">in _zones.txt, more under Commands</span></h2><div class="wrap"><table><thead><tr><th>Name</th><th>Position</th><th>Size</th><th>Near</th><th>Ghost</th><th>Public map</th><th>Speed limit</th><th>Driving in</th><th>Driving out</th><th>Label</th><th>In it</th><th></th></tr></thead><tbody id="zl"></tbody></table></div>
<h2>Props <span class="mut" id="propcount"></span></h2><div class="wrap" style="max-height:480px"><table><thead><tr><th>ID</th><th>Model</th><th>Position</th><th>Owner</th><th>Flags</th></tr></thead><tbody id="prl"></tbody></table></div></section>

<section class="tab" id="t-plugins"><div class="row" style="margin-bottom:8px"><button id="plreload">Reload all</button><button class="d" id="plunload">Unload all</button><button id="pllist">Rescan (plugin list)</button></div>
<div class="wrap"><table><thead><tr><th>Plugin</th><th>Version</th><th>Status</th><th>Memory</th><th>Handlers</th><th>Commands</th><th>Timers</th><th>Calls</th><th>CPU</th><th></th></tr></thead><tbody id="pgl"></tbody></table></div></section>

<section class="tab" id="t-sessions"><p class="mut" id="sesssum"></p><div class="wrap"><table><thead><tr><th>Name</th><th>ID</th><th>IP</th><th>Key</th><th>Joined</th><th>Left</th><th>Time on</th><th>How</th></tr></thead><tbody id="sl"></tbody></table></div></section>
</main><script>
)P",
// ---- JS: helpers, polling, header ----
R"P(const $=id=>document.getElementById(id);
let tok='';try{tok=localStorage.getItem('ot_admin_token')||''}catch(e){}
$('tok').value=tok;
$('tok').onchange=()=>{tok=$('tok').value.trim();try{localStorage.setItem('ot_admin_token',tok)}catch(e){}tick(true)};
const S={status:null,players:[],cities:[],zones:[],props:[],bans:[],mutes:[],reports:[],modlog:[],roles:{roles:[],members:[]},jobs:[],plugins:[],sessions:[],
 logSeq:0,chatSeq:0,prevNet:null,prevStates:{},rates:{},sel:null,tab:'overview',authed:false};
async function api(path,params){
 const o={headers:{Authorization:'Bearer '+tok}};
 if(params){o.method='POST';o.body=new URLSearchParams(params)}
 const r=await fetch(path,o);const j=await r.json().catch(()=>({error:'bad reply ('+r.status+')'}));
 if(!r.ok)throw new Error(j.error||String(r.status));return j}
function el(tag,attrs,...kids){const e=document.createElement(tag);
 for(const k in attrs||{}){const v=attrs[k];if(k==='class')e.className=v;else if(k==='style')e.style.cssText=v;
  else if(k.startsWith('on'))e[k]=v;else if(v!==undefined&&v!==null&&v!==false)e.setAttribute(k,v)}
 for(const c of kids.flat())if(c!==null&&c!==undefined&&c!==false)e.append(c.nodeType?c:String(c));return e}
const td=(...k)=>el('td',null,...k),tdn=(...k)=>el('td',{class:'n'},...k);
const btn=(t,f,cls)=>el('button',{class:cls||'',onclick:f},t);
const badge=(t,c,title)=>el('span',{class:'badge b-'+c,title:title||''},t);
function empty(tb,cols,t){tb.append(el('tr',null,el('td',{class:'mut',colspan:cols},t)))}
function dur(s){s=Math.max(0,Math.floor(s));const d=Math.floor(s/86400),h=Math.floor(s/3600)%24,m=Math.floor(s/60)%60;
 return d?d+'d '+h+'h':h?h+'h '+m+'m':m?m+'m '+(s%60)+'s':s+'s'}
function bytes(b){return b<1024?b+' B':b<1048576?(b/1024).toFixed(1)+' KB':b<1073741824?(b/1048576).toFixed(1)+' MB':(b/1073741824).toFixed(2)+' GB'}
const kmh=v=>Math.abs(v)*3.6,mph=v=>Math.abs(v)*2.23694;
const clock=s=>{s=((s%86400)+86400)%86400;return String(Math.floor(s/3600)).padStart(2,'0')+':'+String(Math.floor(s/60)%60).padStart(2,'0')};
const when=ms=>new Date(ms).toLocaleString(),hhmm=ms=>new Date(ms).toLocaleTimeString();
function heading(q){const[w,x,y,z]=q;const fx=-2*(x*z+w*y),fz=-(1-2*(x*x+y*y));return{fx,fz,deg:(Math.atan2(fx,-fz)*180/Math.PI+360)%360}}
const compass=d=>['N','NE','E','SE','S','SW','W','NW'][Math.round(d/45)%8];
function nearest(x,z){let best=null,bd=1e18;for(const c of S.cities){const d=(c.x-x)**2+(c.z-z)**2;if(d<bd){bd=d;best=c}}
 return best?{city:best,km:Math.sqrt(bd)/1000}:null}
const gearTxt=g=>g>0?'D'+g:g<0?'R'+(-g):'N';
const pbar=v=>el('span',{class:'bar',title:Math.round(v*100)+'%'},el('i',{style:'width:'+Math.round(v*100)+'%'}));
async function act(path,params,what){try{const r=await api(path,params);tick(true);return r}catch(e){alert(what+' failed: '+e.message)}}
async function run(line,quiet){try{const r=await api('/api/cmd',{line});showOut(line,r.lines);pollLog();if(!quiet)tick(true);return r}
 catch(e){showOut(line,[{text:'error: '+e.message}])}}
function showOut(line,lines){const o=$('cmdout');o.textContent='> '+line+'\n'+(lines.length?lines.map(l=>l.text).join('\n'):'(no output)')}
const RM=['left','timed out','replaced','server shutdown','kicked','banned'];
const TM=['local','off'],RMODE=['client decides','clone','rv'];

function chip(label,value,sub,title){return el('div',{class:'chip',title:title||''},el('span',null,label),el('b',null,value),sub?el('span',null,sub):null)}
function renderHeader(){const s=S.status;if(!s)return;
 $('title').textContent=s.name;document.title=s.name+' - opentruck admin';
 $('sub').textContent='build '+s.rev+' · protocol v'+s.proto+' · up '+dur(s.uptime_s);
 let net='—',netsub='',cpu='—';
 if(S.prevNet){const dt=(s.uptime_s-S.prevNet.up)||1,dtm=Math.max(.5,(performance.now()-S.prevNet.t)/1000);
  const ib=(s.net.in_bytes-S.prevNet.n.in_bytes)/dtm,ob=(s.net.out_bytes-S.prevNet.n.out_bytes)/dtm;
  const ip=(s.net.in_packets-S.prevNet.n.in_packets)/dtm,op=(s.net.out_packets-S.prevNet.n.out_packets)/dtm;
  net=bytes(Math.round(ib))+'/s ↓';netsub=bytes(Math.round(ob))+'/s ↑ · '+Math.round(ip)+'/'+Math.round(op)+' pkt/s';
  cpu=(Math.max(0,s.cpu_ms-S.prevNet.cpu)/(dtm*10)).toFixed(1)+'%'}
 S.prevNet={n:s.net,t:performance.now(),up:s.uptime_s,cpu:s.cpu_ms};
 const tr=s.traffic_auto?'auto':s.traffic_shared?'shared':TM[s.traffic_mode]||'?';
 const own=S.players.find(p=>p.id===s.traffic_owner);
 $('chips').replaceChildren(
  chip('Players',s.players+' / '+s.max,'peak '+s.peak+' · '+s.joins+' joins'),
  chip('Game time',s.time_known?clock(s.day_secs):'unknown',s.time_known?'×'+(+s.time_rate).toFixed(1)+' speed':'set by first player or `time`'),
  chip('Weather',s.rain?'🌧 Rain':'☀ Clear','next roll in '+dur(s.weather_left_s)+' · '+Math.round(s.rain_chance*100)+'% rain'),
  chip('AI traffic',tr,(own?'owner '+own.name:'no owner')+' · '+s.traffic_cars+' cars'+(s.handover?' · handover':''),s.traffic_plugin?'policy: plugin '+s.traffic_plugin:''),
  chip('Network',net,netsub||'in / out',  'total in '+bytes(s.net.in_bytes)+', out '+bytes(s.net.out_bytes)),
  chip('Server process',cpu,bytes(s.mem_bytes)+' RAM'),
  chip('Sync',s.state_hz+' Hz','remotes: '+(RMODE[s.remote_mode]||'?')+(s.ghost_plugin?' · ghosts: '+s.ghost_plugin:'')),
  chip('World',s.props+' props',s.jobs+' jobs · '+s.plugins_running+'/'+s.plugins+' plugins'));
 $('c-players').textContent=s.players;$('c-mod').textContent=s.reports?s.reports+(s.reports===1?' report':' reports'):s.bans+s.mutes?(s.bans+'·'+s.mutes):'';
 $('c-plugins').textContent=s.plugins||''}
async function tick(force){
 try{const[s,ps]=await Promise.all([api('/api/status'),api('/api/players')]);
  S.authed=true;$('err').textContent='';$('tokbox').style.display=tok?'none':'flex';
  const now=performance.now();
  for(const p of ps){const prev=S.prevStates[p.id];if(prev&&now>prev.t)S.rates[p.id]=(p.states-prev.n)/((now-prev.t)/1000);S.prevStates[p.id]={n:p.states,t:now}}
  S.status=s;S.players=ps;renderHeader();renderPlayers();drawMap();
  if(!S.cities.length&&s.companies)S.cities=await api('/api/cities');
  pollChat();if(S.tab==='console'||force)pollLog();
  if(force||(++S.slow%3===0))pollTab()}
 catch(e){S.authed=false;$('tokbox').style.display='flex';
  $('err').textContent=/token/i.test(e.message)?'Enter the admin token (admin_token.txt next to the server exe)':'Error: '+e.message}}
S.slow=0;
)P",
// ---- JS: players, map ----
R"P(function statusBadges(p){const b=[];
 if(!p.state)b.push(badge('loading','mut','no position yet'));if(p.paused)b.push(badge('paused','warn'));
 if(p.ghost)b.push(badge('ghost','info'));if(p.guest)b.push(badge('guest','info'));if(p.group)b.push(badge('group '+p.group,'info'));if(p.muted)b.push(badge('muted','bad'));
 if(p.traffic_owner)b.push(badge('traffic owner','ok','AI traffic comes from this game'));
 if(p.parked)b.push(badge('parked','mut','standing still, so the server passes it on every 2 s only'));if(p.trailer)b.push(badge('trailer','mut'));if(!p.authed)b.push(badge('no key','warn','no player key: bans by IP/name only'));
 if(p.heard_s>3)b.push(badge('silent '+dur(p.heard_s),'bad'));return b}
function nameCell(p){return el('span',null,el('span',{style:p.name_rgb?'color:'+p.name_rgb:''},p.name),
 p.role?el('span',{class:'badge',style:'color:'+p.role_rgb+';margin-left:6px'},p.role):null)}
function speedTxt(p){return p.state?mph(p.speed_ms).toFixed(0)+' mph · '+kmh(p.speed_ms).toFixed(0)+' km/h':'—'}
function nearTxt(p){if(!p.state)return '—';const n=nearest(p.x,p.z);return n?n.city.name+' ('+n.km.toFixed(n.km<10?1:0)+' km)':'—'}
function idTxt(id){const t=id.replace(/[._]/g,' ');return t.charAt(0).toUpperCase()+t.slice(1)}
function haulTxt(p){return p.trailer?[p.trailer_type?idTxt(p.trailer_type):'Trailer',p.cargo?idTxt(p.cargo):'empty'].join(' · '):''}
function actions(p){return el('span',{class:'row'},
 btn('Map',()=>{select(p.id);$('m-follow').value=p.id;location.hash='overview'}),
 btn(p.muted?'Unmute':'Mute',()=>{if(p.muted)run('unmute '+p.id);else{const m=prompt('Mute '+p.name+' for how many minutes? (0 = until unmuted)','10');if(m!==null)run('mute '+p.id+' '+(parseInt(m)||0))}}),
 btn('Update',()=>{if(confirm('Push the current client build to '+p.name+'?'))act('/api/update',{id:p.id},'Update')}),
 btn('Kick',()=>{const r=prompt('Kick '+p.name+'?\nReason (shown to the player, optional):','');if(r!==null)act('/api/kick',{id:p.id,reason:r},'Kick')}),
 btn('Ban',()=>{const d=prompt('Ban '+p.name+(p.key?' (their key, and IP '+p.ip+' for a day)':' (IP '+p.ip+' only, they have no key)')+'?\nFor how long: 30m, 12h, 7d, 2w or perm',p.key?'perm':'7d');if(d===null)return;
  const r=prompt('Reason (shown to the player, optional):','');if(r!==null)act('/api/ban',{id:p.id,reason:r,duration:d.trim()},'Ban')},'d'))}
function detail(p){if(!p)return el('div');const h=heading(p.q),v=p.vel,dl=el('dl',{class:'kv'});
 const kv=(k,...v)=>dl.append(el('dt',null,k),el('dd',null,...v));
 kv('Player','#'+p.id+' ',nameCell(p));kv('Address',el('span',{class:'mono'},p.ip+':'+p.port));
 kv('Player key',p.key?el('span',{class:'mono'},p.key):'none (old client or not proven yet)');
 kv('Position',p.state?el('span',{class:'mono'},p.x.toFixed(1)+', '+p.y.toFixed(1)+', '+p.z.toFixed(1)):'—',p.state_age_s>3?' ('+dur(p.state_age_s)+' old)':'');
 kv('Truck',p.truck_name||'—');if(p.trailer)kv('Hauling',haulTxt(p));kv('Drove here',p.driven_h.toFixed(1)+' h');
 kv('Near',nearTxt(p));kv('Speed',speedTxt(p));
 kv('Heading',p.state?Math.round(h.deg)+'° '+compass(h.deg):'—');
 kv('Velocity',el('span',{class:'mono'},v.map(a=>a.toFixed(1)).join(', ')+' m/s'));
 kv('Engine',p.rpm?Math.round(p.rpm)+' rpm':'—');
 if(p.drive)kv('Pedals',el('span',null,'throttle ',pbar(p.drive.throttle),'  brake ',pbar(p.drive.brake),'  clutch ',pbar(p.drive.clutch),'  gear '+gearTxt(p.drive.gear)));
 if(p.trailer_pos)kv('Trailer position',el('span',{class:'mono'},p.trailer_pos.map(a=>a.toFixed(1)).join(', ')));
 kv('AI traffic',(p.traffic_owner?'owner · ':'')+'mode '+(TM[p.traffic_mode]||p.traffic_mode)+(p.traffic_shared?' · gets shared':'')+((p.traffic_caps&2)?' · handover':''));
 kv('Packets',p.states+' states in ('+(S.rates[p.id]||0).toFixed(1)+'/s) · '+p.relayed+' relayed out');
 kv('Last heard',p.heard_s.toFixed(1)+' s ago');kv('Online',dur(p.online_s));kv('Status',...statusBadges(p));
 return el('div',{class:'card'},dl,el('div',{class:'row',style:'margin-top:10px'},actions(p)))}
function select(id){S.sel=S.sel===id?null:id;renderPlayers();drawMap()}
function renderPlayers(){const ps=S.players,pl=$('pl'),ov=$('ov-pl');pl.replaceChildren();ov.replaceChildren();
 if(!ps.length){empty(pl,12,'No players online');empty(ov,2,'No players online')}
 const fol=$('m-follow'),fv=fol.value;fol.replaceChildren(el('option',{value:''},'nobody'),...ps.map(p=>el('option',{value:p.id},p.name)));fol.value=fv;
 for(const p of ps){const h=heading(p.q),sel=S.sel===p.id;
  pl.append(el('tr',{class:'click'+(sel?' sel':''),onclick:e=>{if(e.target.tagName!=='BUTTON')select(p.id)}},tdn(p.id),td(nameCell(p)),td(p.truck_name||'—',el('div',{class:'mut',style:'font-size:12px'},haulTxt(p))),tdn(speedTxt(p)),
   tdn(p.drive?gearTxt(p.drive.gear)+' · '+Math.round(p.rpm)+' rpm':p.rpm?Math.round(p.rpm)+' rpm':'—'),
   tdn(p.state?Math.round(h.deg)+'° '+compass(h.deg):'—'),td(nearTxt(p)),td(...statusBadges(p)),tdn(dur(p.online_s)),
   tdn(p.heard_s<1?'now':p.heard_s.toFixed(1)+'s'),tdn((S.rates[p.id]||0).toFixed(1)),td(actions(p))));
  ov.append(el('tr',{class:'click'+(sel?' sel':''),onclick:()=>select(p.id)},td(nameCell(p),el('div',{class:'mut',style:'font-size:12px'},nearTxt(p))),
   tdn(speedTxt(p).split(' · ')[0],el('div',null,...statusBadges(p).slice(0,2)))))}
 const sp=ps.find(p=>p.id===S.sel);$('pl-detail').replaceChildren(sp?detail(sp):'');$('ov-detail').replaceChildren(sp?detail(sp):'')}

const M={cx:-40000,cz:-20000,s:0.004,fit:false,drag:null,css:{}};
const cv=$('map'),cx2=cv.getContext('2d');
function mapColors(){const cs=getComputedStyle(document.documentElement);for(const k of['fg','mut','acc','line','map','mapline','info','ok','card'])M.css[k]=cs.getPropertyValue('--'+k).trim()}
function fitTo(pts,pad){if(!pts.length)return;let a=1e18,b=-1e18,c=1e18,d=-1e18;for(const p of pts){a=Math.min(a,p.x);b=Math.max(b,p.x);c=Math.min(c,p.z);d=Math.max(d,p.z)}
 const w=cv.clientWidth,h=cv.clientHeight;M.cx=(a+b)/2;M.cz=(c+d)/2;M.s=Math.min(w/Math.max(b-a+pad,1),h/Math.max(d-c+pad,1));drawMap()}
function toScr(x,z){return[(x-M.cx)*M.s+cv.clientWidth/2,(z-M.cz)*M.s+cv.clientHeight/2]}
function drawMap(){if(!S.tab||S.tab!=='overview')return;const dpr=devicePixelRatio||1,w=cv.clientWidth,h=cv.clientHeight;
 if(cv.width!==Math.round(w*dpr)||cv.height!==Math.round(h*dpr)){cv.width=Math.round(w*dpr);cv.height=Math.round(h*dpr)}
 if(!M.css.fg)mapColors();const g=cx2,C=M.css;g.setTransform(dpr,0,0,dpr,0,0);g.clearRect(0,0,w,h);
 if(!M.fit&&S.cities.length){M.fit=true;fitTo(S.cities,20000);return}
 const fol=S.players.find(p=>String(p.id)===$('m-follow').value);if(fol&&fol.state){M.cx=fol.x;M.cz=fol.z}
 // grid every 10/50/100 km depending on zoom
 const step=[1000,5000,10000,50000,100000].find(st=>st*M.s>60)||100000;g.strokeStyle=C.mapline;g.lineWidth=1;g.beginPath();
 const x0=M.cx-w/2/M.s,z0=M.cz-h/2/M.s;for(let x=Math.floor(x0/step)*step;x<x0+w/M.s;x+=step){const[sx]=toScr(x,0);g.moveTo(sx,0);g.lineTo(sx,h)}
 for(let z=Math.floor(z0/step)*step;z<z0+h/M.s;z+=step){const[,sy]=toScr(0,z);g.moveTo(0,sy);g.lineTo(w,sy)}g.stroke();
 g.font='11px system-ui,sans-serif';g.textBaseline='middle';
 if($('m-cities').checked)for(const c of S.cities){const[sx,sy]=toScr(c.x,c.z);if(sx<-50||sy<-20||sx>w+50||sy>h+20)continue;
  g.fillStyle=C.mut;g.beginPath();g.arc(sx,sy,c.companies>12?3:2,0,7);g.fill();
  if($('m-labels').checked&&(M.s>0.02||c.companies>=(M.s>0.008?6:14))){g.fillText(c.name,sx+5,sy)}}
 if($('m-props').checked){g.fillStyle=C.info;for(const p of S.props){const[sx,sy]=toScr(p.x,p.z);g.fillRect(sx-1.5,sy-1.5,3,3)}}
 for(const z of S.zones){const[sx,sy]=toScr(z.x,z.z),r=Math.max(z.r*M.s,2);g.strokeStyle=z.ghost?C.info:C.acc;g.lineWidth=1.5;g.beginPath();if(z.corners.length){for(let i=0;i<z.corners.length;i+=2)g.lineTo(...toScr(z.corners[i],z.corners[i+1]));g.closePath()}else g.arc(sx,sy,r,0,7);g.stroke();
  if(r>12){g.fillStyle=C.mut;g.fillText(z.name,z.corners.length?sx:sx+r+4,sy)}}
 for(const p of S.players){if(!p.state)continue;const[sx,sy]=toScr(p.x,p.z),hd=heading(p.q),a=Math.atan2(hd.fz,hd.fx),sel=S.sel===p.id;
  if(p.trailer_pos){const[tx,ty]=toScr(p.trailer_pos[0],p.trailer_pos[2]);g.strokeStyle=C.mut;g.lineWidth=2;g.beginPath();g.moveTo(sx,sy);g.lineTo(tx,ty);g.stroke();
   g.fillStyle=C.mut;g.fillRect(tx-3,ty-3,6,6)}
  const col=p.paused?C.mut:p.role?p.role_rgb:C.acc;g.save();g.translate(sx,sy);g.rotate(a);g.fillStyle=col;g.strokeStyle=sel?C.fg:C.card;g.lineWidth=sel?2.5:1.5;
  g.beginPath();g.moveTo(11,0);g.lineTo(-7,-7);g.lineTo(-3,0);g.lineTo(-7,7);g.closePath();g.fill();g.stroke();g.restore();
  if($('m-names').checked||sel){g.fillStyle=C.fg;g.font=(sel?'600 ':'')+'12px system-ui,sans-serif';g.fillText(p.name+(Math.abs(p.speed_ms)>1?'  '+kmh(p.speed_ms).toFixed(0)+' km/h':''),sx+12,sy-10);g.font='11px system-ui,sans-serif'}}
 $('m-info').textContent='grid '+(step/1000)+' km · drag to pan, wheel to zoom, click a truck'}
cv.onpointerdown=e=>{M.drag={x:e.clientX,y:e.clientY,cx:M.cx,cz:M.cz,moved:false};cv.setPointerCapture(e.pointerId);cv.classList.add('drag')};
cv.onpointermove=e=>{if(!M.drag)return;const dx=e.clientX-M.drag.x,dy=e.clientY-M.drag.y;if(Math.abs(dx)+Math.abs(dy)>3){M.drag.moved=true;$('m-follow').value=''}
 if(M.drag.moved){M.cx=M.drag.cx-dx/M.s;M.cz=M.drag.cz-dy/M.s;drawMap()}};
cv.onpointerup=e=>{cv.classList.remove('drag');const d=M.drag;M.drag=null;if(d&&!d.moved){const r=cv.getBoundingClientRect(),mx=e.clientX-r.left,my=e.clientY-r.top;
 let best=null,bd=400;for(const p of S.players){if(!p.state)continue;const[sx,sy]=toScr(p.x,p.z),dd=(sx-mx)**2+(sy-my)**2;if(dd<bd){bd=dd;best=p}}if(best)select(best.id)}};
cv.onwheel=e=>{e.preventDefault();const r=cv.getBoundingClientRect(),mx=e.clientX-r.left-cv.clientWidth/2,my=e.clientY-r.top-cv.clientHeight/2;
 const wx=M.cx+mx/M.s,wz=M.cz+my/M.s,f=Math.exp(-e.deltaY*0.0015);M.s=Math.min(2,Math.max(0.0005,M.s*f));
 if(!$('m-follow').value){M.cx=wx-mx/M.s;M.cz=wz-my/M.s}drawMap()};
$('m-fit').onclick=()=>{const pts=S.players.filter(p=>p.state);if(pts.length)fitTo(pts,pts.length>1?4000:3000)};
$('m-world').onclick=()=>fitTo(S.cities,20000);
for(const id of['m-cities','m-labels','m-props','m-names','m-follow'])$(id).onchange=drawMap;
addEventListener('resize',drawMap);matchMedia('(prefers-color-scheme: dark)').onchange=()=>{mapColors();drawMap()};
)P",
// ---- JS: tabs, chat, console, commands ----
R"P(function showTab(){const t=(location.hash||'#overview').slice(1);S.tab=document.getElementById('t-'+t)?t:'overview';
 for(const a of $('tabs').children)a.classList.toggle('on',a.dataset.t===S.tab);
 for(const s of document.querySelectorAll('.tab'))s.classList.toggle('on',s.id==='t-'+S.tab);
 if(S.tab==='overview')requestAnimationFrame(drawMap);if(S.authed){pollTab();if(S.tab==='console')pollLog()}}
addEventListener('hashchange',showTab);
function logClass(t){return/error|fail|refused|crash|fault/i.test(t)?'e':/warn|kick|ban|timeout|strike/i.test(t)?'w':/^chat:|^cmd/i.test(t)?'c':''}
async function pollLog(){try{const lines=await api('/api/log?after='+S.logSeq);if(!lines.length)return;const box=$('log'),f=$('logf').value.toLowerCase();
 for(const l of lines){S.logSeq=l.seq;const d=el('div',{class:logClass(l.text)},el('span',{class:'t'},hhmm(l.t)),l.text);if(f&&!l.text.toLowerCase().includes(f))d.style.display='none';box.append(d)}
 while(box.childNodes.length>2000)box.firstChild.remove();if($('logscroll').checked)box.scrollTop=box.scrollHeight}catch(e){}}
$('logf').oninput=()=>{const f=$('logf').value.toLowerCase();for(const d of $('log').children)d.style.display=!f||d.textContent.toLowerCase().includes(f)?'':'none'};
$('logclear').onclick=()=>$('log').replaceChildren();
const CK=['','server','system','private'];
async function pollChat(){try{const lines=await api('/api/chat?after='+S.chatSeq);if(!lines.length)return;
 for(const l of lines){S.chatSeq=l.seq;
  const who=l.kind===1?el('b',{style:'color:var(--acc)'},'[server] '):l.kind===2?el('span',{class:'mut'},'[to #'+l.to+'] '):
   el('b',null,l.name+(l.kind===3?' → #'+l.to:l.kind===100?' → group '+l.to:'')+': ');
  for(const box of[$('chatlog'),$('ov-chat')]){box.append(el('div',{class:l.kind===2?'mut':''},el('span',{class:'t'},hhmm(l.t)),who.cloneNode(true),l.text));
   while(box.childNodes.length>500)box.firstChild.remove();box.scrollTop=box.scrollHeight}}}catch(e){}}
$('saybtn').onclick=()=>{const t=$('say').value.trim();if(t){run('say '+t,true);$('say').value=''}};
$('say').onkeydown=e=>{if(e.key==='Enter')$('saybtn').click()};
const hist=[];let hi=0;try{hist.push(...JSON.parse(localStorage.getItem('ot_cmd_hist')||'[]'))}catch(e){}hi=hist.length;
$('cmdbtn').onclick=()=>{const t=$('cmd').value.trim();if(!t)return;run(t);if(hist[hist.length-1]!==t)hist.push(t);while(hist.length>50)hist.shift();hi=hist.length;
 try{localStorage.setItem('ot_cmd_hist',JSON.stringify(hist))}catch(e){}$('cmd').value=''};
$('cmd').onkeydown=e=>{if(e.key==='Enter')$('cmdbtn').click();else if(e.key==='ArrowUp'&&hi>0){$('cmd').value=hist[--hi];e.preventDefault()}
 else if(e.key==='ArrowDown'){hi=Math.min(hist.length,hi+1);$('cmd').value=hist[hi]||'';e.preventDefault()}};

// Every server command (server_cmd.txt). Args: [name, label, type, optional]. Types: player (online id), text, rest (rest of
// the line), num, color, time, select:<a|b>, plugin, role.
const CMDS=[
['Players','players','List everyone online (id, address, key, role, position, speed) in the log',[]],
['Players','kick','Disconnect a player; the reason is shown to them',[['id','Player','player'],['reason','Reason','rest',1]],1],
['Players','ban','Ban a player\'s key, and their IP for a day',[['id','Player','player'],['time','30m, 12h, 7d, 2w or perm','text',1],['reason','Reason','rest',1]],1],
['Players','ban','Ban by IP, name or key (works for offline players)',[['what','Match','select:ip|name|key'],['value','Value','text'],['time','30m, 12h, 7d, 2w or perm','text',1],['reason','Reason','rest',1]],1],
['Players','unban','Lift a ban by its number (see bans)',[['n','Ban #','num']]],
['Players','bans','List all bans in the log',[]],
['Players','banlist','List the shared ban lists this server follows in the log',[]],
['Players','banlist add','Follow a ban list: who is on it can\'t join here',[['url','https:// address','text']]],
['Players','banlist remove','Stop following a ban list',[['url','https:// address','text']]],
['Players','banlist ignore','Let a player in who is on one of the lists',[['key','Player key','text']]],
['Players','banlist export','Write your own bans to ban_list.txt, to share them',[]],
['Players','recovery','Who asked for their account back with a recovery key',[]],
['Players','recovery show','Does this player have a recovery key?',[['key','Player key','text']]],
['Players','recovery move','Let another player key open an account. The key before it stops working',[['key','Account','text'],['new','New player key','text']],1],
['Players','recovery reset','Forget an account\'s recovery key, the next one counts',[['key','Account','text']],1],
['Players','device','Which PCs staff may use, and who is waiting (with --staff-devices on)',[]],
['Players','device allow','Let a player\'s role count on the PC they play on now',[['id','Player id','num'],['pc','Device, see device','text']]],
['Players','device forget','Take a player\'s allowed PCs away',[['key','Player key','text'],['pc','Device (optional)','text',1]],1],
['Players','groups','List the groups and who is in them in the log',[]],
['Players','allow','List the allowlist in the log',[]],
['Players','allow','Add a player to the allowlist (used with --allowlist on)',[['who','Player id or key','player'],['name','Name (optional)','rest',1]]],
['Players','disallow','Take a player off the allowlist (kicks them if the list is on)',[['who','Player id or key','player']],1],
['Players','update','Push the published client build (or a given build) to everyone or one player',[['who','all / player id / name','text',1,'all'],['build','Build id (optional)','text',1]],1],
['Players','money','List the 20 richest players in the log',[]],
['Players','playtime','List the 20 players who drove the most in the log',[]],
['Players','trust','A new player is no guest from now on (--guest-hours)',[['who','Player id or key','player']]],
['Players','untrust','Take that back',[['who','Player id or key','player']]],
['Server','domain','Where do players land who only type your domain? Looks up its SRV record',[['name','Domain','text']]],
['Plugins','api','List the tokens outside tools have for the web API',[]],
['Plugins','api add','Make one. The token is in _api_tokens.txt',[['name','Name','text'],['r','read,chat,jobs,kick','text']]],
['Plugins','api remove','Take one away',[['name','Name','text']],1],
['Players','money add','Give a player money on this server (a negative amount takes it)',[['who','Player id or key','player'],['amount','Amount','num']]],
['Players','money set','Set a player\'s balance on this server',[['who','Player id or key','player'],['amount','Amount','num']]],
['Chat','say','Announce a server message to everyone',[['text','Message','rest']]],
['Chat','mute','Mute a player in chat',[['id','Player','player'],['min','Minutes (0 = until unmuted)','num',1]]],
['Chat','unmute','Let a muted player chat again',[['id','Player id, key or IP','player']]],
['Chat','mutes','List mutes in the log',[]],
['Players','modlog','The newest kicks, bans, mutes and role changes, and who did them',[['find','Player, key, action or word (optional)','rest',1]]],
['Chat','reports','List the reports players sent',[['all','Closed ones too','select:|all',1]]],
['Chat','report','Show one report with what that player wrote in chat',[['n','Report #','num']]],
['Chat','report close','Mark a report as done',[['n','Report #','num'],['note','Note for the mod log','rest',1]]],
['Roles','roles','List roles and the players that have them',[]],
['Roles','role define','Create or change a role and its colours',[['name','Role name','text'],['rgb','Role colour','color'],['name_rgb','Name colour (optional)','text',1]]],
['Roles','role delete','Delete a role (its players show as members)',[['name','Role','role']],1],
['Roles','role allow','Let a role do something in plugins (see the plugin for the name)',[['role','Role, or member for everyone','role'],['permission','Permission, like jobs.post or jobs.*','text']]],
['Roles','role disallow','Take a permission away again',[['role','Role, or member for everyone','role'],['permission','Permission','text']]],
['Roles','role set','Give a player (online id or key id) a role; none removes it',[['who','Player id or key','player'],['role','Role (or none)','role'],['name_rgb','Name colour #rrggbb (optional)','text',1]]],
['World','time','Set the shared time of day now',[['t','Time','time']]],
['World','weather','Show the weather and the next roll',[]],
['World','weather','Set rain or clear now (minutes optional: the native random length)',[['w','Weather','select:clear|rain'],['min','Minutes','num',1]]],
['World','weather chance','Chance of rain at each roll (0..1)',[['c','Chance','num']]],
['World','hz','STATE rate clients send at (1..60); empty shows it',[['n','Hz','num',1]]],
['World','rule','Set a game setting for everyone until the server restarts. player = their own',[['n','Rule','select:fatigue|fines|fuel|speed-limit|traffic-density|game-jobs'],['v','on, off, player, or a number (km/h, 0-10)','text']]],
['World','zone add','Make a zone around a player',[['name','Name','text'],['r','Radius in metres','num'],['who','Player','player']]],
['World','zone corner','Add a corner where a player is, 3 make a zone. In order around the area',[['name','Name','text'],['who','Player','player']]],
['World','zone label','Shown at the top of the screen of who drives in (empty: nothing)',[['name','Zone','text'],['text','Label','text',1]]],
['World','zone enter','What players read when they drive in (empty: nothing)',[['name','Zone','text'],['text','Text','text',1]]],
['World','zone leave','What players read when they drive out (empty: nothing)',[['name','Zone','text'],['text','Text','text',1]]],
['Jobs','job list','List server jobs in the log',[]],
['Jobs','job post','Post a job everyone sees (SCS tokens, e.g. company and city ids)',[['sc','From company','text'],['sy','From city','text'],['dc','To company','text'],['dy','To city','text'],['cargo','Cargo','text'],['h','Hours (72)','num',1],['u','Urgency 0-2 (2)','num',1]]],
['Jobs','job remove','Remove a job by id, or all',[['id','Job id or all','text']],1],
['Plugins','plugin list','Rescan the plugins folder and list plugins in the log',[]],
['Plugins','plugin reload','Reload one plugin or all',[['id','Plugin id or all','plugin']]],
['Plugins','plugin unload','Unload one plugin or all',[['id','Plugin id or all','plugin']],1]];
function renderCmds(){const box=$('cmdcards');box.replaceChildren();let group='',grid;
 for(const[g,name,desc,args,danger]of CMDS){if(g!==group){group=g;box.append(el('h2',null,g));grid=el('div',{class:'cards'});box.append(grid)}
  const inputs=args.map(([n,label,type,opt,def])=>{let i;
   if(type.startsWith('select:'))i=el('select',null,...type.slice(7).split('|').map(o=>el('option',{value:o},o)));
   else if(type==='color')i=el('input',{type:'color',value:'#e0774f',title:label});
   else if(type==='time')i=el('input',{type:'time',value:'12:00'});
   else{i=el('input',{placeholder:label+(opt?'':' *'),type:type==='num'?'text':'text',inputmode:type==='num'?'decimal':null,list:type==='player'?'dl-players':type==='plugin'?'dl-plugins':type==='role'?'dl-roles':null});if(def)i.value=def}
   i.dataset.opt=opt?1:'';i.title=label;return i});
  const go=()=>{const parts=[name];for(const i of inputs){const v=i.value.trim();if(!v){if(i.dataset.opt)continue;i.focus();return}parts.push(v)}
   const line=parts.join(' ');if(danger&&!confirm('Run: '+line+' ?'))return;run(line)};
  for(const i of inputs)if(i.tagName==='INPUT')i.onkeydown=e=>{if(e.key==='Enter')go()};
  grid.append(el('div',{class:'card'},el('code',null,name+' '+args.map(a=>a[3]?'['+a[0]+']':'<'+a[0]+'>').join(' ')),el('p',null,desc),
   el('div',{class:'row'},...inputs,el('button',{class:danger?'d':'p',onclick:go},'Run'))))}}
function datalists(){const mk=(id,opts)=>{let d=$(id);if(!d){d=el('datalist',{id});document.body.append(d)}d.replaceChildren(...opts.map(([v,l])=>el('option',{value:v},l)))};
 mk('dl-players',S.players.map(p=>[p.id,p.name]));mk('dl-plugins',[['all','every plugin'],...S.plugins.map(p=>[p.id,p.name])]);
 mk('dl-roles',[['none','remove the role'],...S.roles.roles.map(r=>[r.name,r.rgb])])}
)P",
// ---- JS: moderation, world, plugins, sessions, start ----
R"P(async function pollTab(){const t=S.tab;try{
 if(t==='moderation'){[S.bans,S.mutes,S.roles,S.reports,S.modlog]=await Promise.all([api('/api/bans'),api('/api/mutes'),api('/api/roles'),api('/api/reports'),api('/api/modlog')]);renderReports();renderMod();renderModlog()}
 else if(t==='world'){[S.jobs,S.props,S.zones]=await Promise.all([api('/api/jobs'),api('/api/props'),api('/api/zones')]);renderWorld()}
 else if(t==='plugins'){S.plugins=await api('/api/plugins');renderPlugins()}
 else if(t==='sessions'){S.sessions=await api('/api/sessions');renderSessions()}
 else if(t==='overview'){S.zones=await api('/api/zones');if($('m-props').checked)S.props=await api('/api/props')}
 else if(t==='commands'&&!S.cmdLists){S.cmdLists=1;[S.plugins,S.roles]=await Promise.all([api('/api/plugins'),api('/api/roles')])}
 datalists()}catch(e){}}
const wide=(...k)=>el('td',{style:'white-space:normal;min-width:260px;overflow-wrap:anywhere'},...k);
function renderReports(){const t=$('rpl'),all=$('repall').checked,open=S.reports.filter(r=>!r.closed).length,list=S.reports.filter(r=>all||!r.closed);t.replaceChildren();
 $('repcount').textContent=S.reports.length?'('+open+' open)':'';if(!list.length)empty(t,7,all?'No reports. Players send them with /report <name> <reason>':'No open reports');
 for(const r of list){const on=S.players.find(p=>(p.key||p.ip)===r.who),n='x'in r?nearest(r.x,r.z):null;
  t.append(el('tr',null,tdn(r.id),tdn(when(r.when*1000)),td(el('b',null,r.name),' ',on?badge('online #'+on.id,'ok'):null,el('div',{class:'mut mono'},r.who)),
   wide(r.reason,r.lines.map(l=>el('div',{class:'mut',style:'font-size:12px'},hhmm(l.t)+' '+r.name+': '+l.text)),r.closed?el('div',{class:'mut'},'Closed by '+r.closed_by+', '+when(r.closed*1000)+(r.note?': '+r.note:'')):null),
   td(r.by,el('div',{class:'mut mono'},r.by_who)),td(n?n.city.name+' ('+n.km.toFixed(n.km<10?1:0)+' km)':'—'),
   td(el('span',{class:'row'},r.closed?null:btn('Close',()=>{const c=prompt('Close report #'+r.id+'?\nNote for the mod log (optional):','');if(c!==null)run(('report close '+r.id+' '+c).trim())}),
    btn('Ban',()=>{const d=prompt('Ban '+r.name+' ('+r.who+')?\nFor how long: 30m, 12h, 7d, 2w or perm','7d');if(d===null)return;const c=prompt('Reason (shown to the player, optional):','');
     if(c!==null)act('/api/ban',on?{id:on.id,reason:c,duration:d.trim()}:{[r.who.includes('.')?'ip':'key']:r.who,reason:c,duration:d.trim()},'Ban')},'d')))))}}
$('repall').onchange=renderReports;
function renderModlog(){const t=$('modl'),f=$('modf').value.trim().toLowerCase();t.replaceChildren();
 const list=S.modlog.filter(m=>!f||[m.action,m.name,m.who,m.details,m.by].join(' ').toLowerCase().includes(f));if(!list.length)empty(t,6,f?'Nothing matches':'Nothing yet');
 for(const m of list)t.append(el('tr',null,tdn(when(m.when*1000)),td(m.action),td(m.name||'—'),td(el('span',{class:'mono'},m.who||'—')),wide(m.details),td(m.by)))}
$('modf').oninput=renderModlog;
function renderMod(){const bl=$('bl');bl.replaceChildren();if(!S.bans.length)empty(bl,8,'No bans');
 for(const b of S.bans)bl.append(el('tr',null,tdn(b.id),tdn((b.ip||'—')+(b.ip_until?' (until '+when(b.ip_until*1000)+')':'')),td(b.name||(b.who?b.who+' (not matched)':'—')),td(el('span',{class:'mono'},b.key||'—')),td(b.reason||''),tdn(when(b.when*1000)),tdn(b.until?when(b.until*1000):'never'),
  td(btn('Unban',()=>act('/api/unban',{ban:b.id},'Unban')))));
 const ml=$('ml');ml.replaceChildren();if(!S.mutes.length)empty(ml,4,'Nobody is muted');
 for(const m of S.mutes)
  ml.append(el('tr',null,td(m.name),td(el('span',{class:'mono'},m.who)),tdn(m.left_s?dur(m.left_s):'until unmuted'),td(btn('Unmute',()=>run('unmute '+m.who)))));
 const rl=$('rl');rl.replaceChildren();if(!S.roles.roles.length)empty(rl,6,'No roles (Commands → role define)');
 for(const r of S.roles.roles){const n=S.roles.members.filter(m=>m.role.toLowerCase()===r.name.toLowerCase()).length;
  rl.append(el('tr',null,td(el('span',{style:'color:'+r.rgb+';font-weight:600'},r.name)),td(el('span',{class:'sw',style:'background:'+r.rgb}),r.rgb),
   td(r.name_rgb?[el('span',{class:'sw',style:'background:'+r.name_rgb}),r.name_rgb]:el('span',{class:'mut'},'default')),tdn(n),td(r.may.join(', ')||'—'),
   td(r.synced?el('span',{class:'mut'},'synced'):btn('Delete',()=>{if(confirm('Delete role '+r.name+'?'))run('role delete '+r.name)},'d'))))}
 if(S.roles.everyone_may.length)rl.append(el('tr',null,td(el('span',{class:'mut'},'everyone')),td(''),td(''),td(''),td(S.roles.everyone_may.join(', ')),td('')));
 const rm=$('rm');rm.replaceChildren();if(!S.roles.members.length)empty(rm,5,'Nobody has a role');
 for(const m of S.roles.members)rm.append(el('tr',null,td(el('span',{class:'mono'},m.key)),td(m.role),td(m.note||'—'),
  td(m.online?badge('online #'+m.online,'ok'):el('span',{class:'mut'},'offline')),td(m.synced?el('span',{class:'mut'},'synced'):btn('Remove role',()=>{if(confirm('Remove '+(m.note||m.key)+'\'s role?'))run('role set '+m.key+' none')}))))}
function renderZones(){const zl=$('zl');zl.replaceChildren();if(!S.zones.length)empty(zl,12,'No zones');
 for(const z of S.zones){const n=nearest(z.x,z.z);zl.append(el('tr',null,td(z.name),tdn(z.x.toFixed(0)+', '+z.z.toFixed(0)),tdn(z.corners.length?z.corners.length/2+' corners':z.r+' m'),td(n?n.city.name+' ('+n.km.toFixed(n.km<10?1:0)+' km)':'—'),
  td(z.ghost?badge('ghost','info'):'no'),td(z.map?'yes':'no'),td(z.limit_kmh?z.limit_kmh+' km/h':'no'),td(z.enter||'—'),td(z.leave||'—'),td(z.label||'—'),tdn(z.players),
  td(btn(z.ghost?'Make solid':'Make ghost',()=>run('zone ghost '+z.name+(z.ghost?' off':' on'))),' ',btn(z.map?'Hide on map':'Show on map',()=>run('zone map '+z.name+(z.map?' off':' on'))),' ',btn('Remove',()=>{if(confirm('Remove the zone '+z.name+'?'))run('zone remove '+z.name)},'d'))))}}
function renderWorld(){const s=S.status;if(!s)return;renderZones();const wc=$('worldcards');
 const timeIn=el('input',{type:'time',value:s.time_known?clock(s.day_secs):'12:00'}),minIn=el('input',{placeholder:'minutes (optional)',inputmode:'decimal'});
 const chIn=el('input',{value:s.rain_chance,inputmode:'decimal',style:'max-width:80px'}),hzIn=el('input',{value:s.state_hz,inputmode:'numeric',style:'max-width:80px'});
 const own=S.players.find(p=>p.id===s.traffic_owner);
 if(!wc.dataset.built||document.activeElement.closest('#worldcards')===null)wc.replaceChildren(
  el('div',{class:'card'},el('h3',null,'Time of day'),el('b',{style:'font-size:22px'},s.time_known?clock(s.day_secs):'unknown'),
   el('p',null,s.time_known?'runs at ×'+(+s.time_rate).toFixed(1):'taken from the first player who joins'),el('div',{class:'row'},timeIn,btn('Set time',()=>run('time '+timeIn.value),'p'))),
  el('div',{class:'card'},el('h3',null,'Weather'),el('b',{style:'font-size:22px'},s.rain?'🌧 Rain':'☀ Clear'),el('p',null,'next roll in '+dur(s.weather_left_s)),
   el('div',{class:'row'},minIn,btn('Rain',()=>run('weather rain '+minIn.value.trim())),btn('Clear',()=>run('weather clear '+minIn.value.trim()))),
   el('div',{class:'row'},el('span',{class:'mut'},'Rain chance per roll'),chIn,btn('Set',()=>run('weather chance '+chIn.value.trim())))),
  el('div',{class:'card'},el('h3',null,'AI traffic'),el('dl',{class:'kv'},el('dt',null,'Mode'),el('dd',null,s.traffic_auto?'auto':s.traffic_shared?'shared':TM[s.traffic_mode]),
   el('dt',null,'Owner'),el('dd',null,own?own.name+' (#'+own.id+')':'none'),el('dt',null,'Cars'),el('dd',null,String(s.traffic_cars)),
   el('dt',null,'States relayed'),el('dd',null,String(s.traffic_states)),el('dt',null,'Handover'),el('dd',null,s.handover?'on':'off'),
   el('dt',null,'Policy plugin'),el('dd',null,s.traffic_plugin||'none'))),
  el('div',{class:'card'},el('h3',null,'Rules'),el('dl',{class:'kv'},...Object.entries(s.rules).flatMap(([n,r])=>[el('dt',null,n),el('dd',null,(r.value==='player'?'their own':r.value)+(r.plugin?' (plugin '+r.plugin+')':''))])),el('p',null,'Change them under Commands')),
  el('div',{class:'card'},el('h3',null,'Sync'),el('dl',{class:'kv'},el('dt',null,'Remote trucks'),el('dd',null,RMODE[s.remote_mode]||'?'),
   el('dt',null,'Ghost policy'),el('dd',null,s.ghost_plugin?'plugin '+s.ghost_plugin:'clients (paused = ghost)'),el('dt',null,'Admin connections'),el('dd',null,String(s.http_conns))),
   el('div',{class:'row'},el('span',{class:'mut'},'STATE rate'),hzIn,el('span',{class:'mut'},'Hz'),btn('Set',()=>run('hz '+hzIn.value.trim())))));
 wc.dataset.built=1;
 $('jobcount').textContent=S.jobs.length?'('+S.jobs.length+')':'';const jl=$('jl');jl.replaceChildren();if(!S.jobs.length)empty(jl,6,'No server jobs (Commands → job post)');
 for(const j of S.jobs)jl.append(el('tr',null,tdn(j.id),td(j.desc),tdn(j.hours),tdn(['low','normal','high'][j.urgency]||j.urgency),td((j.owner?'plugin '+j.owner:'admin')+(j.only_for?', only for '+j.only_for:'')),
  td(btn('Remove',()=>{if(confirm('Remove job '+j.id+'?'))run('job remove '+j.id)},'d'))));
 $('propcount').textContent='('+S.props.length+' · '+s.props_saved+' saved · '+s.props_plugin+' from plugins · '+s.props_attached+' attached)';
 const prl=$('prl');prl.replaceChildren();if(!S.props.length)empty(prl,5,'No props');
 for(const p of S.props){const owner=p.plugin?'plugin '+p.plugin:p.owner?(S.players.find(q=>q.id===p.owner)||{name:'#'+p.owner}).name:'layout';
  prl.append(el('tr',null,tdn(p.id),td(el('span',{class:'mono'},p.path)),tdn(p.x.toFixed(0)+', '+p.y.toFixed(0)+', '+p.z.toFixed(0)),td(owner),
   td(p.saved?badge(p.layout?'layout '+p.layout:'saved','ok'):badge('temp','mut'),p.attached?badge('attached','info'):null,p.solid?badge('solid','warn'):null,p.light?badge('light','info'):null)))}}
function renderPlugins(){const t=$('pgl');t.replaceChildren();if(!S.plugins.length)empty(t,10,'No plugins (or --plugins off)');
 for(const p of S.plugins)t.append(el('tr',null,td(el('b',null,p.name||p.id),el('div',{class:'mut mono',style:'font-size:11.5px'},p.id+(p.author?' · '+p.author:''))),
  td(p.version||'—'),td(badge(p.status,p.running?'ok':/error|fault|fail/i.test(p.status)?'bad':'mut'),p.client_only?badge('client only','info'):null,
   p.error?el('div',{class:'mono',style:'color:var(--bad);font-size:11.5px;white-space:pre-wrap;max-width:420px'},p.error):null),
  tdn(p.running?bytes(p.mem)+' (peak '+bytes(p.mem_peak)+')':'—'),tdn(p.handlers),tdn(p.commands),tdn(p.timers),tdn(p.calls),tdn(p.cpu_ms.toFixed(1)+' ms'),
  td(el('span',{class:'row'},btn('Reload',()=>run('plugin reload '+p.id)),btn('Unload',()=>{if(confirm('Unload '+p.id+'?'))run('plugin unload '+p.id)},'d')))))}
$('plreload').onclick=()=>run('plugin reload all');$('plunload').onclick=()=>{if(confirm('Unload every plugin?'))run('plugin unload all')};$('pllist').onclick=()=>run('plugin list');
function renderSessions(){const s=S.status,t=$('sl');t.replaceChildren();
 $('sesssum').textContent=s?s.joins+' joins since the server started, peak '+s.peak+' players at once (newest 200 kept)':'';
 if(!S.sessions.length)empty(t,8,'Nobody has joined yet');const now=Date.now();
 for(const x of S.sessions)t.append(el('tr',null,td(x.name),tdn(x.id),tdn(x.ip),td(el('span',{class:'mono'},x.key||'—')),tdn(when(x.joined)),
  tdn(x.left?when(x.left):badge('online','ok')),tdn(dur(((x.left||now)-x.joined)/1000)),td(x.left?(RM[x.reason]||'?'):'')))}
$('bb').onclick=()=>{const v=$('bv').value.trim();if(!v)return;act('/api/ban',{[$('bk').value]:v,reason:$('br').value,duration:$('bd').value.trim()},'Ban');$('bv').value='';$('br').value=''};
renderCmds();showTab();tick(true);setInterval(tick,1000);
</script></body></html>
)P",
};

std::string admin_page() {
    std::string page;
    for (const char *part : g_page_parts) page += part;
    return page;
}
