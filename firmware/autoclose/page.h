// The board's own page, at http://flaps.local on the home network or
// http://192.168.4.1 on the board's network. No Arduino types: a plain string.
#pragma once
#ifndef PROGMEM
#define PROGMEM
#endif
static const char PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Flaps</title>
<style>
:root{color-scheme:light dark;--bg:light-dark(#f5f3f4,#141012);--ink:light-dark(#1b1416,#eee6e8);--mut:light-dark(#6a5f63,#a99da1);--line:light-dark(#dfd6d9,#3a3034);--acc:light-dark(#6e1428,#e8a0b0);--on:light-dark(#fff,#1b1416);--panel:light-dark(#fff,#1d181a)}
*{box-sizing:border-box}
body{margin:0 auto;max-width:640px;padding:20px 16px 48px;font:16px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--ink)}
h1,h2,h3{font-family:Georgia,serif;font-weight:500;line-height:1.2;margin:0}
h1{font-size:26px}h2{font-size:21px;margin:32px 0 12px}h3{font-size:20px}
a{color:var(--acc)}p{margin:0 0 10px}.mut{color:var(--mut);font-size:14px}
.card{background:var(--panel);border:1px solid var(--line);border-radius:4px;padding:16px;margin-top:12px}
.big{font:500 32px/1.1 Georgia,serif;margin:8px 0 4px}
label{display:flex;align-items:center;justify-content:space-between;gap:12px;min-height:44px;border-top:1px solid var(--line)}
label.col{display:block;border:0;padding-top:8px}
input,button{font:inherit;color:inherit}
input[type=number]{width:88px;text-align:right}
input:not([type=checkbox]){padding:9px 10px;border:1px solid var(--line);border-radius:3px;background:var(--bg)}
label.col input{width:100%;margin-top:4px}
input[type=checkbox]{width:22px;height:22px;accent-color:var(--acc)}
button{min-height:44px;padding:0 16px;border:1px solid var(--acc);border-radius:3px;background:none;color:var(--acc);font-weight:600;cursor:pointer}
button.p{background:var(--acc);color:var(--on)}
button:focus-visible,input:focus-visible,summary:focus-visible{outline:2px solid var(--acc);outline-offset:2px}
.row{display:flex;flex-wrap:wrap;gap:8px;margin-top:12px}
table{width:100%;border-collapse:collapse;font-size:14px}td{padding:6px 8px 6px 0;border-top:1px solid var(--line);vertical-align:top}
td:last-child{text-align:right;color:var(--mut);white-space:nowrap;padding-right:0}
summary{min-height:44px;display:flex;align-items:center;cursor:pointer;font-weight:600;color:var(--acc)}
#msg{position:fixed;left:16px;right:16px;bottom:16px;max-width:608px;margin:auto;background:var(--ink);color:var(--bg);padding:12px 16px;border-radius:4px}
[hidden]{display:none!important}
</style></head><body>
<h1>Flaps</h1>
<p class="mut" id="top" role="status">Connecting</p>
<div id="flaps"></div>
<div class="card" id="learn" hidden><h3>Adding a flap</h3><p id="ltext" style="margin-top:8px" role="status"></p><div class="row"><button id="lstop">Stop</button></div></div>
<div class="row"><button id="add">Add a flap</button></div>
<h2>Warning</h2>
<div class="card" style="padding-block:4px">
<label style="border:0">Seconds of warning before it closes<input type="number" id="warn" min="3" max="60"></label>
<label>Buzzer (needs the added part)<input type="checkbox" id="buzzer"></label>
<p class="mut" id="quiet" hidden></p>
</div>
<h2>What happened</h2>
<table id="ev"></table>
<p class="mut" style="margin-top:12px"><a href="/log">Log</a> · <a href="/old">Older log</a></p>
<h2>Connections</h2>
<details><summary>Home Wi-Fi</summary>
<p class="mut" id="wifi"></p>
<form id="fnet"><label class="col">Network name<input name="ssid" maxlength="32" autocapitalize="off" autocorrect="off"></label>
<label class="col">Password<input name="pass" type="password" maxlength="63" autocomplete="off"></label>
<div class="row"><button class="p">Join</button></div></form></details>
<details><summary>Website</summary>
<p class="mut" id="site"></p>
<form id="fsite"><label class="col">Address<input name="site" type="url" placeholder="https://" maxlength="120"></label>
<label class="col">Key of this board, from the website<input name="token" type="password" maxlength="80" autocomplete="off"></label>
<div class="row"><button class="p">Save</button></div></form></details>
<div id="msg" role="alert" hidden></div>
<script>
const $=id=>document.getElementById(id);
const KIND={boot:'Board started',press:'Switch pressed',opened:'Opened',closed:'Closed',warning:'Warning',sent:'Press sent',not_sent:'The drive did not take the press',autoclosed:'Closed by the board',blocked:'Did not close, waiting for you',kept_open:'Kept open',odd:'Neither open nor closed',silent:'The drive does not answer',answers:'The drive answers again',resting:'Waiting: too many moves in 10 minutes',learned:'Flap added',removed:'Flap removed',module:'Radio module'};
const STATE={unknown:'Asking the drive',closed:'Closed',open:'Open',warning:'Closes in a moment',closing:'Closing',blocked:'Did not close'};
const ago=s=>s<60?s+' s':s<5400?Math.round(s/60)+' min':s<129600?Math.round(s/3600)+' h':Math.round(s/86400)+' d';
const clock=s=>Math.floor(s/60)+':'+String(s%60).padStart(2,'0');
let msgT;
function say(t){$('msg').textContent=t;$('msg').hidden=false;clearTimeout(msgT);msgT=setTimeout(()=>$('msg').hidden=true,5000)}
async function post(path,data){
  try{const r=await fetch(path,{method:'POST',headers:{'X-Flaps':'1','Content-Type':'application/x-www-form-urlencoded'},body:new URLSearchParams(data)});
    if(!r.ok)say(await r.text());tick();return r.ok}catch{say('The board does not answer.');return false}}
const set=(flap,key,value)=>post('/set',{flap,key,value});
function el(tag,props,...kids){const e=Object.assign(document.createElement(tag),props);e.append(...kids);return e}
const cards={};
function card(id){
  const c={};
  c.name=el('input',{maxLength:20,ariaLabel:'Name',onchange:()=>c.name.value.trim()&&set(id,'name',c.name.value.trim())});
  c.name.style.cssText='font:500 20px Georgia,serif;width:100%;border-color:transparent;padding:4px 0;background:none';
  c.state=el('div',{className:'big'});c.sub=el('p',{className:'mut'});
  c.auto=el('input',{type:'checkbox',onchange:()=>set(id,'auto',c.auto.checked?1:0)});
  c.delay=el('input',{type:'number',min:1,max:60,onchange:()=>set(id,'delay',Math.round(c.delay.value*60))});
  c.keep=el('button',{textContent:'Keep open',onclick:()=>post('/act',{do:'keep',flap:id})});
  c.close=el('button',{className:'p',textContent:'Close now',onclick:()=>post('/act',{do:'close',flap:id})});
  c.gone=el('button',{textContent:'Remove',onclick:()=>{if(c.gone.dataset.sure){post('/act',{do:'remove',flap:id})}else{c.gone.dataset.sure=1;c.gone.textContent='Remove for good?';setTimeout(()=>{delete c.gone.dataset.sure;c.gone.textContent='Remove'},4000)}}});
  c.radio=el('p',{className:'mut'});c.heard=el('p',{className:'mut'});
  c.watch=el('button',{textContent:'Watch for 30 s',onclick:async()=>{if(await post('/act',{do:'watch',flap:id}))say('Watching. Move the flap now.')}});
  c.box=el('div',{className:'card'},c.name,c.state,c.sub,el('label',{},'Close by itself',c.auto),el('label',{},'Minutes before it closes',c.delay),
    el('div',{className:'row'},c.close,c.keep),el('details',{},el('summary',{textContent:'More'}),c.radio,c.heard,el('div',{className:'row'},c.watch,c.gone)));
  $('flaps').append(c.box);return c}
const put=(e,k,v)=>{if((e.type==='checkbox'||document.activeElement!==e)&&e[k]!==v)e[k]=v};
async function tick(){
  let s;try{s=await(await fetch('/state')).json()}catch{$('top').textContent='The board does not answer.';return}
  $('top').textContent=(s.module?'':'The radio module does not answer. ')+'Running for '+ago(s.up)+(s.rssi?', Wi-Fi '+s.rssi+' dBm':'')+'.';
  for(const f of s.flaps){
    const c=cards[f.id]??=card(f.id);
    put(c.name,'value',f.name);put(c.auto,'checked',!!f.auto);put(c.delay,'value',String(f.delay/60));
    const lost=f.trouble&&f.state!=='blocked';
    c.state.textContent=!lost?STATE[f.state]:f.trouble===2?'Neither open nor closed':f.state==='unknown'?'No answer':'Last seen: '+STATE[f.state].toLowerCase();
    c.sub.textContent=lost?(f.trouble===1?'The drive does not answer, so the board cannot close this flap. Check that the drive has power and that the board is close enough.':'So the board does not close it. Move it with its switch.'):f.state==='open'?(f.left>=0?'Closes in '+clock(f.left)+'. ':f.hold?'Kept open for another '+ago(f.hold)+', set on the website. ':'Stays open. ')+'Open for '+ago(f.for)+'.':
      f.state==='closed'?'For '+ago(f.for)+'.':f.state==='blocked'?'Something kept it from closing. Close it with the switch.':f.state==='warning'?'Press the button on the board to keep it open.':'';
    c.close.hidden=!['open','blocked'].includes(f.state);c.keep.hidden=!['open','warning'].includes(f.state);
    c.radio.textContent=`Drive ${f.id}. Last answer ${f.asked<0?'never':ago(f.asked)+' ago'}`+(f.raw>=0?`, position byte ${f.raw.toString(16).padStart(2,'0').toUpperCase()}`:'')+'. '+(f.ears?`Presses heard ${f.heard}, missed ${f.missed}.`:'Its switch is not listened to: the board finds it open by asking once a minute.');
    c.heard.textContent=s.watch===f.id?(s.watching?'Watching now. ':'')+'Position bytes when watched: '+(s.answers||'none yet')+'.':'';
    c.watch.hidden=s.watching||s.learn>0&&s.learn<4}
  for(const id in cards)if(!s.flaps.some(f=>f.id===id)){cards[id].box.remove();delete cards[id]}
  put($('warn'),'value',String(s.warn));put($('buzzer'),'checked',!!s.buzzer);
  $('quiet').hidden=!s.quiet;$('quiet').textContent='No sound for another '+ago(s.quiet)+', set on the website.';
  $('learn').hidden=!s.learn;$('ltext').textContent=s.learnText;$('lstop').textContent=s.learn>3?'Close':'Stop';$('add').hidden=s.learn>0&&s.learn<4;
  const names=Object.fromEntries(s.flaps.map(f=>[f.id,f.name]));
  $('ev').replaceChildren(...s.events.slice().reverse().map(e=>el('tr',{},el('td',{textContent:(names[e.flap]??(e.flap||'Board'))}),el('td',{textContent:KIND[e.kind]+(e.kind==='odd'?' ('+e.value.toString(16).padStart(2,'0').toUpperCase()+')':e.kind==='module'?(e.value?' answers':' stopped answering'):'')}),el('td',{textContent:ago(e.ago)}))));
  $('wifi').textContent=s.ip?`On ${s.ssid}, address ${s.ip}, Wi-Fi channel ${s.channel}.`+(s.clash?' That channel overlaps Blum’s radio: choose 6 or 13 on your router.':' That channel is clear of Blum’s radio.'):s.ssid?`Trying to join ${s.ssid}.`:'Not set up. The board works without it.';
  $('site').textContent=!s.site?'Not set up. The board works without it.':s.siteAgo>=0?`${s.site}, last exchange ${ago(s.siteAgo)} ago.`:`${s.site}, no exchange yet`+(s.siteCode?` (answer ${s.siteCode}).`:'.')
}
$('add').onclick=()=>post('/act',{do:'learn'});$('lstop').onclick=()=>post('/act',{do:'stop'});
$('warn').onchange=()=>set('','warn',$('warn').value);$('buzzer').onchange=()=>set('','buzzer',$('buzzer').checked?1:0);
for(const id of ['fnet','fsite'])$(id).onsubmit=async e=>{e.preventDefault();if(await post('/net',new FormData(e.target)))say(id==='fnet'?'Joining. The page moves to http://flaps.local on your home network.':'Saved.')};
tick();setInterval(tick,2000);
</script></body></html>)HTML";
