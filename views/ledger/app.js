/* Delicious in Skyrim - Prisma "Restaurant Ledger" (02/03 design + user decisions of 09.12.2026).
 * The DLL is the only truth (guests, stock, costs); this page shows lists and sends actions.
 * C++ -> JS: DIS.receive(type, payload) with ledger.init / ledger.state / ledger.result / ledger.close,
 *            DIS.input(action, pressed, device)
 * JS -> C++: dis_ledger_ready, dis_ledger_action {op,...}, dis_ledger_sound, dis_ledger_close, dis_ledger_log
 * Controller (user layout, no Y / D-pad left-right / shoulders / triggers): D-pad up/down + left stick move,
 *   left stick right / A open the actions, left stick left / B back, right stick left/right tabs, X quick action,
 *   View help. Keyboard: arrows/WASD, Enter, Insert back, Esc close, Q/E tabs, F quick action, H help.
 * Plain ES5 (Ultralight). All visible texts are English. */
(function () {
  'use strict';
  function spoilTxt(sp) { if (!sp || sp.length < 2) return ''; var h = sp[0]; return h < 1 ? 'spoils within the hour' : h < 48 ? 'spoils in ' + Math.round(h) + ' h' : 'spoils in ' + Math.round(h / 24) + ' days'; }   // 15.12.2026 spoilage

  var STAR = '★';
  var REPEAT_DELAY = 260, REPEAT_RATE = 55, FADE_MS = 900;
  var TABS = [{ id: 'orders', name: 'Orders' }, { id: 'menu', name: 'Menu Board' }, { id: 'kitchen', name: 'Kitchen' }, { id: 'cellar', name: 'Cellar' }, { id: 'sink', name: 'Wash Tub' }, { id: 'warm', name: 'Warming Table' }, { id: 'icecellar', name: 'Ice Cellar' }, { id: 'supplier', name: 'Supplier' }, { id: 'cookplan', name: "Cook's Plan" }, { id: 'plating', name: 'Plating Table' }, { id: 'furnish', name: 'Furnish' },
    { id: 'design', name: 'Design' }, { id: 'build', name: 'Expand & Build' }, { id: 'stock', name: 'Stock' }, { id: 'staff', name: 'Status' }, { id: 'skills', name: 'Skills' }];
  var RULES = [{ id: 'high', name: 'Best stars first' }, { id: 'low', name: 'Lowest stars first' }, { id: 'min3', name: 'Only 3' + STAR + ' and better' }, { id: 'min4', name: 'Only 4' + STAR + ' and better' }];

  // panel: 'all' = ledger book (overview with every tab), 'orders' = serving pass, 'menu' = menu board (only that panel)
  var PANEL_TITLE = { all: 'Restaurant Ledger', orders: 'Serving Pass', menu: 'Menu Board', architect: "Architect's Table", plating: 'Plating Table',
    design: 'Design Table', cellarbuild: "Cellar Architect's Table",
    sink: 'Wash Tub', warm: 'Warming Table', icecellar: 'Ice Cellar', supplier: 'Supplier', cookplan: "Cook's Plan" };
  // 14.12.2026: the restaurant architect's table (like the garden's) - only the buying tabs
  // 14.12.2026 user: every area has its OWN place where its menu opens, each menu only holds what belongs to it ("Uebersichtlichkeit").
  // ledger book = accounts (status, stock); serving pass = orders (+ open/close); menu board; plating table; kitchen board (sink, crockery,
  // cook plan, warming table, water, batches); cellar board (drinks supplier, ice cellar, storerooms); design book; architect's table =
  // expand & build + furnish. The skill tree comes from Lumi ("I want to learn something").
  // 14.12.2026 user (3rd): kitchen + cellar boards dropped again - every device has its own page (see devicePage)
  // 14.12.2026 user (2nd): architect's table upstairs (back, by the cellar stairs) = restaurant building; a SECOND architect's table in
  // the cellar = everything built down there; a separate design table = designs + decorations (furnish)
  // 17.12.2026 user: the ledger book is gone - the menu board also shows status and stock
  var PANEL_TABS = { all: ['staff', 'stock'], menu: ['menu', 'staff', 'stock'], design: ['design', 'furnish'] };
  var CELLAR_BUILD = ['station_cellar', 'ice_cellar_1', 'ice_cellar_2', 'cellar_casks_1', 'cellar_casks_2', 'cellar_casks_3', 'cellar_casks_4',
    'station_cheese_press', 'station_cheese_press_2', 'station_pickling_barrel', 'station_pickling_barrel_2', 'station_mead_keg', 'station_mead_keg_2',
    'station_brew_kettle', 'station_preserving_pot', 'station_preserving_pot_2', 'station_churn', 'station_smoker', 'station_icebarrel',
    'pantry_1', 'pantry_2', 'pantry_3', 'pantry_4'];
  function visTabs() { var l = PANEL_TABS[S.panel]; return l ? TABS.filter(function (t) { return l.indexOf(t.id) >= 0; }) : []; }
  var S = { open: false, device: 'kbm', st: null, panel: 'all', tab: 'orders', col: 0, row: 0, act: 0, help: false, reqId: 0, busy: false };

  // ------------------------------------------------------------------------------------------ helpers
  function $(id) { return document.getElementById(id); }
  function esc(s) { return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]; }); }
  function call(name, obj) { var f = window[name]; if (typeof f === 'function') { try { f(JSON.stringify(obj || {})); } catch (e) { /* ignore */ } } }
  function sound(id) { call('dis_ledger_sound', { id: id }); }
  function log(m) { call('dis_ledger_log', { msg: String(m) }); }
  function clamp(v, a, b) { return v < a ? a : (v > b ? b : v); }
  function total(a) { var t = 0; for (var i = 0; i < (a ? a.length : 0); i++) t += a[i] || 0; return t; }
  function starsText(row) { var p = []; for (var i = 5; i >= 1; i--) if (row && row[i - 1]) p.push(i + STAR + '×' + row[i - 1]); return '<span class="dim">' + p.join(' ') + '</span>'; }
  function pips(n) { var s = ''; for (var i = 1; i <= 5; i++) s += i <= n ? STAR : '<span class="e">' + STAR + '</span>'; return '<span class="pips">' + s + '</span>'; }
  // 27.12.2026 Codex ingredient icons (icons/ingredients/<id>.png); wood, stone etc. have none and hide themselves
  function ico(kind, id, cls) { return id ? '<img class="ico' + (cls ? ' ' + cls : '') + '" src="icons/' + kind + '/' + esc(id) + '.png" alt="" onerror="this.style.display=\'none\'">' : ''; }
  function stockText(a) { var p = []; for (var i = 4; i >= 0; i--) if (a && a[i]) p.push(a[i] + '×' + (i + 1) + STAR); return p.length ? p.join(' ') : '<span class="bad">sold out</span>'; }
  function hours(h) { h = Math.max(0, Math.round(h)); if (h < 1) return '< 1 h'; if (h < 48) return h + ' h'; return Math.floor(h / 24) + ' d ' + (h % 24 ? (h % 24) + ' h' : ''); }
  function clock(h) { var hh = Math.floor(h), mm = Math.floor((h - hh) * 60); return (hh < 10 ? '0' : '') + hh + ':' + (mm < 10 ? '0' : '') + mm; }
  function pct(x) { return Math.round((x || 0) * 100) + '%'; }
  function toast(msg, info) { var t = $('toast'); t.textContent = msg; t.className = 'show' + (info ? ' info' : ''); clearTimeout(toast.t); toast.t = setTimeout(function () { t.className = ''; }, 4200); }
  // controller in use: hide the mouse pointer (the right stick moved it, user test point 13)
  function setDevice(d) { S.device = d || 'kbm'; document.body.className = S.device === 'gamepad' ? 'gp' : ''; }
  function on(sel, ev, fn) { var l = document.querySelectorAll(sel); for (var i = 0; i < l.length; i++) l[i].addEventListener(ev, fn); }
  function act(op, extra) {
    if (S.busy) return;
    var o = extra || {}; o.op = op; o.requestId = ++S.reqId;
    call('dis_ledger_action', o);
  }
  // 14.12.2026 gold sink: built things cost gold plus materials (reputation only where still set)
  function costText(u, long) {
    var p = [];
    if (u.gold) p.push(u.gold.toLocaleString('en-US') + ' gold' + (long && S.st && S.st.gold < u.gold ? ' (you have ' + S.st.gold + ')' : ''));
    if (u.rep) p.push(Math.round(u.rep) + (long ? ' reputation' : ' rep'));
    return p.length ? p.join(' + ') : (long ? 'free' : '');
  }
  function costHtml(u) {
    if (!u) return '';
    var h = '<div class="kv"><span>Cost</span><span>' + costText(u, true) + '</span></div>';
    (u.materials || []).forEach(function (m) {
      h += '<div class="mat ' + (m.have >= m.qty ? 'ok' : 'bad') + '">' + esc(m.name) + ' ' + m.qty + (m.minStars > 1 ? ' (' + m.minStars + STAR + '+)' : '') + ' · have ' + m.have + '</div>';
    });
    if (u.build === 'carpenter' && u.hours) h += '<div class="kv"><span>Carpenter</span><span>' + u.hours + ' h build time</span></div>';
    if (u.effects) h += '<div class="kv"><span>Effect</span><span>' + esc(u.effects) + '</span></div>';
    if (u.reason) h += '<div class="sub bad">' + esc(u.reason) + '</div>';
    return h;
  }
  function statusBadge(u) {
    if (!u) return '';
    if (u.status === 'owned') return '<span class="badge good">built</span>';
    if (u.status === 'building') return '<span class="badge warn">building · ' + hours(u.readyIn) + '</span>';
    if (u.status === 'available') return '<span class="badge">available</span>';
    if (u.status === 'cost') return '<span class="badge bad">missing costs</span>';
    return '<span class="badge bad">locked</span>';
  }

  // ------------------------------------------------------------------------------------------ tab models
  // each model: rows() -> [{html, meta, off, hdr}], detail(row) -> html, actions(row) -> [{label, meta, dis, run}]
  var M = {};

  M.orders = {
    rows: function () {
      var st = S.st, r = [];
      r.push({ hdr: true, html: st.cookPhase ? 'Your cook prepares the orders from the menu board' : 'You run the kitchen yourself - guests tell you what they fancy' });
      r.push({ kind: 'status', html: (st.openNow ? '<span class="ok">Open</span>' : '<span class="bad">' + (st.open ? 'Closed (outside opening hours)' : 'Closed') + '</span>') +
        ' · ' + st.hours[0] + ':00 - ' + st.hours[1] + ':00', meta: clock(st.hourNow) });
      if (!st.orders.length) r.push({ hdr: true, html: st.inside ? 'No open orders.' : 'You are not in the restaurant.' });
      st.orders.forEach(function (o) {
        var it = o.hungry ? 'hungry · fancies ' + esc(o.wishText) : o.items.map(function (i) { return esc(i.name); }).join(', ');
        var badge = o.onTray ? '<span class="badge good">on your tray</span>' : o.phase === 'eating' ? '<span class="badge">eating</span>' : o.soldOut ? '<span class="badge bad">sold out</span>' : '';
        var meta = o.phase === 'waiting' ? '<span class="prog' + (o.waited > 30 ? ' late' : '') + '"><span class="fill" style="width:' + Math.min(100, Math.round(100 * o.waited / o.patience)) + '%"></span></span> ' + Math.round(o.waited) + ' min'
          : o.phase === 'eating' ? Math.round(o.eatLeft) + ' min left' : o.phase;
        r.push({ kind: 'order', o: o, html: esc(o.seat || 'Table') + ' · ' + esc(o.typeName) + ' <span class="dim">' + it + '</span>' + badge, meta: meta });
      });
      return r;
    },
    detail: function (row) {
      var st = S.st;
      if (!row) return '';
      if (row.kind === 'status') {
        var h = '<h2>' + esc(st.houseName || 'Restaurant') + '</h2><div class="sub">Expansion ' + st.house + ' · ' + st.seats.active + ' seats in use' + (st.seats.staffOnly ? ' (' + st.seats.staffOnly + ' upstairs' + (st.seats.staffServed ? '' : ', need a server') + ')' : '') + '</div><hr>';
        h += '<div class="kv"><span>Guests now</span><span>' + st.guests + '</span></div>';
        h += '<div class="kv"><span>Your tray</span><span>' + st.tray.used + ' / ' + st.tray.cap + ' orders</span></div>';
        h += '<div class="kv"><span>Cash box</span><span>' + (st.hasCashBox ? st.cashBox + ' gold' : 'no cash box - gold goes to you') + '</span></div>';
        h += '<div class="kv"><span>Servers</span><span>' + (st.servers ? st.servers + (st.strike ? ' <span class="bad">(on strike - wages unpaid)</span>' : '') : 'none - you serve yourself') + '</span></div>';
        if (!st.worldReady) h += '<div class="sub bad">Restaurant layout not found: ' + esc(st.worldProblem) + '</div>';
        h += '<div class="facts">Take an order at the pass, carry it to the guest (walk up to them or activate them). Guests leave after ' + Math.round((st.orders[0] || {}).patience || 90) + ' minutes of waiting.</div>';
        return h;
      }
      var o = row.o, d = '<h2>' + esc(o.typeName) + '</h2><div class="sub">' + esc(o.seat) + ' · ' + esc(o.phase) + '</div><hr>';
      if (o.hungry) return d + '<div class="sub">Hungry. Fancies <b>' + esc(o.wishText) + '</b>.</div><div class="facts">Serve any dish from your warming pass. Every guest has own tastes and expects some quality - a dish they love brings tips and reputation, one they dislike costs reputation.</div>';
      if (o.reaction && o.phase === 'eating') d += '<div class="sub">' + (o.reaction === 'loved' ? '<span class="ok">loves it</span>' : o.reaction === 'disliked' ? '<span class="bad">does not like it</span>' : 'finds it fine') + '</div>';
      o.items.forEach(function (i) { d += '<div class="ing"><span class="n">' + esc(i.name) + (i.star ? ' ' + pips(i.star) : '') + '</span><span class="stars">' + stockText(i.stock) + '</span></div>'; });
      return d;
    },
    actions: function (row) {
      if (!row) return [];
      if (row.kind === 'status') return [
        S.st.autoOpen ? { label: 'Your staff opens and closes by the hours', meta: S.st.hours[0] + ':00-' + S.st.hours[1] + ':00', dis: true, run: function () {} }
          : { label: S.st.open ? 'Close the restaurant' : 'Open the restaurant', meta: S.st.open ? 'seated guests finish' : (S.st.openNow || (S.st.hourNow >= S.st.hours[0] && S.st.hourNow < S.st.hours[1]) ? 'guests will come' : 'outside opening hours'), run: function () { act('toggleOpen'); } },
        { label: 'Take the gold from the cash box', meta: S.st.cashBox + ' gold', dis: !S.st.cashBox, run: function () { act('collectCash'); } }];
      var o = row.o;
      if (o.phase === 'finished course') return [{ label: 'Clear the table', meta: 'then they order the next course', run: function () { act('clearTable', { guest: o.id }); } }];
      if (o.phase !== 'waiting') return [];
      var a = [];
      if (o.hungry) {
        var list = (S.st.dishes || []).filter(function (d) { return total(d.stock) > 0; });
        list.sort(function (x, y) { return (y.category === o.wish) - (x.category === o.wish) || x.name.localeCompare(y.name); });
        list.forEach(function (d) {
          var best = 0; for (var k = 4; k >= 0; k--) if (d.stock[k]) { best = k + 1; break; }
          a.push({ label: 'Serve ' + d.name + ' ' + best + STAR, meta: d.category === o.wish ? 'fits the wish' : esc(d.course), run: function () { act('serveDish', { guest: o.id, dish: d.id, star: best }); } });
        });
        if (!list.length) a.push({ label: 'Nothing cooked yet', meta: 'cook first', dis: true, run: function () {} });
        a.push({ label: 'Apologise and send away', meta: '-1 reputation', run: function () { act('dismiss', { guest: o.id }); } });
        return a;
      }
      if (!o.onTray) a.push({ label: 'Take to my tray', meta: S.st.tray.used + '/' + S.st.tray.cap, dis: o.soldOut || S.st.tray.used >= S.st.tray.cap, run: function () { act('take', { guest: o.id }); } });
      a.push({ label: 'Serve right away', meta: 'skip the walk', dis: o.soldOut && !o.onTray, run: function () { act('serve', { guest: o.id }); } });
      if (o.soldOut) a.push({ label: 'Offer an alternative', meta: 'guest a little less happy', run: function () { act('alternative', { guest: o.id }); } });
      a.push({ label: 'Apologise and send away', meta: '-1 reputation', run: function () { act('dismiss', { guest: o.id }); } });
      return a;
    }
  };

  // 14.12.2026 menu card: main card (10+), starter / dessert card once bought, portions per dish, offers; recipe list in stock / can cook / all
  var CARD_NAME = { main: 'Main card', starter: 'Starter card', dessert: 'Dessert card' };
  var FILTERS = [{ id: 'stock', name: 'In stock' }, { id: 'cook', name: 'In stock or can cook now' }, { id: 'all', name: 'All recipes' }];
  var QTYS = [0, 5, 10, 15, 20, 30, 50], OFFERS = [0, 10, 20, 30];
  function priceLine(p) { if (!p) return ''; var o = []; for (var i = 0; i < p.length; i++) o.push((i + 1) + STAR + ' ' + Math.round(p[i])); return o.join(' · '); }
  M.menu = {
    rows: function () {
      var st = S.st, m = st.menu, r = [];
      S.menuFilter = S.menuFilter || 'cook';
      r.push({ kind: 'mode', html: m.auto ? 'Automatic menu <span class="dim">(dishes with the most portions)</span>' : 'Hand-picked menu', meta: m.entries.length + ' dishes' });
      r.push({ kind: 'special', html: 'Dish of the day: ' + (m.special ? '<span class="st">' + esc(m.specialName) + '</span>' : '<span class="dim">none yet</span>'), meta: m.specialByPlayer ? 'your choice' : 'chosen by the house' });
      (m.cards || [{ id: 'main', slots: m.slots, used: m.entries.length }]).forEach(function (c) {
        if (!c.slots) return;
        r.push({ hdr: true, html: CARD_NAME[c.id] + ' · ' + c.used + ' / ' + c.slots + ' places' + (c.id === 'main' && m.variety ? ' · variety bonus +' + (m.variety * 5) + '%' : '') });
        m.entries.filter(function (e) { return (e.card || 'main') === c.id; }).forEach(function (e) {
          var tag = (e.qty ? ' <span class="dim">' + e.sold + '/' + e.qty + '</span>' : '') + (e.offer ? ' <span class="ok">-' + e.offer + '%</span>' : '') + (m.special === e.dish ? ' <span class="st">of the day</span>' : '');
          r.push({ kind: 'dish', d: e, onMenu: true, html: esc(e.name) + tag, meta: stockText(e.stock) + ' · <span class="' + (e.available > 0 ? 'ok' : 'bad') + '">can serve ' + (e.available || 0) + '</span>' });
        });
      });
      if (m.courses) r.push({ hdr: true, html: 'Guests eat course by course - clear the table in between' + (m.dirty ? ' · ' + m.dirty + ' used plates cleared' : '') });
      var f = FILTERS.filter(function (x) { return x.id === S.menuFilter; })[0];
      r.push({ kind: 'filter', html: 'Recipes: <span class="st">' + f.name + '</span>', meta: 'change' });
      var rest = (st.dishes || []).filter(function (d) {
        if (m.entries.some(function (e) { return e.dish === d.id; })) return false;
        return S.menuFilter === 'all' || d.have > 0 || (S.menuFilter === 'cook' && d.cookable > 0);
      });
      var order = { starter: 0, main: 1, dessert: 2, drink: 3 };
      rest.sort(function (x, y) { return (order[x.course] - order[y.course]) || (y.have > 0) - (x.have > 0) || x.name.localeCompare(y.name); });
      var lastC = null;
      rest.forEach(function (d) {
        if (d.course !== lastC) { lastC = d.course; r.push({ hdr: true, html: { starter: 'Starters', main: 'Mains', dessert: 'Desserts', drink: 'Drinks' }[d.course] || d.course }); }
        var meta = d.have > 0 ? stockText(d.stock) + (d.spoil ? ' <span class="dim">· ' + spoilTxt(d.spoil) + '</span>' : '') : d.cookable > 0 ? '<span class="dim">can cook ' + d.cookable + '</span>' : '<span class="dim">missing ingredients</span>';
        r.push({ kind: 'dish', d: { dish: d.id, name: d.name, course: d.course, card: d.card, stock: d.stock, rule: d.rule, price: d.price, prices: d.prices, rep: d.rep, cookable: d.cookable }, onMenu: false, html: esc(d.name), meta: meta, off: !(d.have > 0) });
      });
      if (!rest.length) r.push({ hdr: true, html: S.menuFilter === 'stock' ? 'Nothing else in the warming pass.' : 'No further recipes for this filter.' });
      return r;
    },
    detail: function (row) {
      if (!row) return '';
      if (row.kind === 'special') return '<h2>Dish of the day</h2><div class="sub">' + (S.st.menu.special ? esc(S.st.menu.specialName) : 'none') + '</div><div class="facts">Each morning the house picks a dish of the day from your menu - or choose one yourself (select a dish, "Make it the dish of the day"). Guests order it much more often; every portion earns +15% gold and +2 reputation.</div>';
      if (row.kind === 'mode') return '<h2>Menu Card</h2><div class="sub">Guests only order what is on the card and in stock.</div><div class="facts">The main card holds 10 different dishes (more with bigger houses). The starter card and the dessert card (5 dishes each) are bought under Build; with them guests eat course by course and you clear the table in between. Set how many portions of a dish you offer today, or put a dish on offer: cheaper, ordered more often, and guests sometimes add a cheap extra.</div>';
      if (row.kind === 'filter') return '<h2>Recipe list</h2><div class="facts">In stock: only dishes in the warming pass. Can cook now: also recipes you have every ingredient for. All recipes: every dish you can sell, even if ingredients are missing.</div>';
      var d = row.d, rule = RULES.filter(function (x) { return x.id === d.rule; })[0] || RULES[0];
      var h = '<h2>' + esc(d.name) + '</h2><div class="sub">' + esc(d.course) + (d.card && d.card !== 'main' ? ' · ' + CARD_NAME[d.card] : '') + ' · ' + Math.round(d.rep || 0) + ' reputation at 3' + STAR + '</div><hr>' +
        '<div class="kv"><span>Price</span><span>' + priceLine(d.prices) + ' gold</span></div>' +
        '<div class="kv"><span>Stock</span><span>' + stockText(d.stock) + '</span></div>' +
        '<div class="kv"><span>Can cook</span><span>' + (d.cookable || 0) + ' more</span></div>' +
        (d.available !== undefined ? '<div class="kv"><span>Can serve today</span><span>' + d.available + ' (finished + still makeable, shared ingredients counted once)</span></div>' : '') +
        (d.temp ? '<div class="kv"><span>Temperature</span><span>' + esc(d.temp) + '</span></div>' : '');
      if (row.onMenu) h += '<div class="kv"><span>Serve</span><span>' + esc(rule.name) + '</span></div><div class="kv"><span>Portions today</span><span>' + (d.qty ? d.sold + ' / ' + d.qty : 'no limit') + '</span></div><div class="kv"><span>Offer</span><span>' + (d.offer ? '-' + d.offer + '%' : 'normal price') + '</span></div>';
      return h;
    },
    actions: function (row) {
      if (!row) return [];
      if (row.kind === 'special') return [];
      if (row.kind === 'filter') return FILTERS.map(function (f) { return { label: 'Show: ' + f.name, meta: S.menuFilter === f.id ? 'current' : '', run: function () { S.menuFilter = f.id; render(); } }; });
      if (row.kind === 'mode') return [{ label: S.st.menu.auto ? 'Switch to a hand-picked menu' : 'Switch to the automatic menu', run: function () { act('menuAuto', { on: !S.st.menu.auto }); } }];
      var d = row.d, a = [], card = (S.st.menu.cards || []).filter(function (c) { return c.id === (d.card || 'main'); })[0];
      a.push(row.onMenu ? { label: 'Remove from the menu', run: function () { act('menuRemove', { dish: d.dish }); } }
        : { label: 'Put on the ' + (CARD_NAME[d.card] || 'menu').toLowerCase(), dis: !!card && card.used >= card.slots && !S.st.menu.auto, run: function () { act('menuAdd', { dish: d.dish }); } });
      a.push({ label: 'Make it the dish of the day', meta: S.st.menu.special === d.dish ? 'current' : 'ordered more often', dis: S.st.menu.special === d.dish, run: function () { act('special', { dish: d.dish }); } });
      if (row.onMenu) {
        QTYS.forEach(function (q) { a.push({ label: q ? 'Offer ' + q + ' portions today' : 'No portion limit', meta: d.qty === q ? 'current' : '', run: function () { act('menuQty', { dish: d.dish, qty: q }); } }); });
        OFFERS.forEach(function (o) { a.push({ label: o ? 'On offer: -' + o + '%' : 'Normal price', meta: d.offer === o ? 'current' : '', run: function () { act('menuOffer', { dish: d.dish, offer: o }); } }); });
        RULES.forEach(function (r) { a.push({ label: 'Serve: ' + r.name, meta: d.rule === r.id ? 'current' : '', run: function () { act('menuRule', { dish: d.dish, rule: r.id }); } }); });
      }
      return a;
    }
  };

  // 14.12.2026 kitchen & cellar: sink, crockery by condition, plates from stone blocks, ice cellar, storeroom fill levels
  var SHAPE_NAME = { flat: 'Flat plates', deep: 'Deep plates', cup: 'Cups' };
  function bar(p) { p = Math.max(0, Math.min(100, p || 0)); return '<span class="dim">' + p + '%</span>'; }
  M.kitchen = {
    rows: function () {
      var k = S.st.kitchen, r = [];
      if (!k) { r.push({ hdr: true, html: 'Kitchen data not available.' }); return r; }
      var sk = k.sink;
      r.push({ hdr: true, html: 'Sink' });
      r.push({ kind: 'sink', html: sk.washing ? 'Washing ' + sk.load + ' vessel' + (sk.load === 1 ? '' : 's') : (k.dirty ? k.dirty + ' used plate' + (k.dirty === 1 ? '' : 's') + ' waiting' : 'Sink empty'),
        meta: sk.washing ? Math.ceil(sk.minutesLeft) + ' min left' : sk.load + '/' + sk.slots + ' places' });
      if (k.barSink && k.barSink.slots) {   // 14.12.2026 cups: own basin at the bar
        var bs = k.barSink;
        r.push({ kind: 'barsink', html: bs.washing ? 'Bar sink: rinsing ' + bs.load + ' cup' + (bs.load === 1 ? '' : 's') : 'Bar sink: ' + (k.dirtyCups ? k.dirtyCups + ' used cup' + (k.dirtyCups === 1 ? '' : 's') + ' waiting' : 'empty'),
          meta: bs.washing ? Math.ceil(bs.minutesLeft) + ' min left' : bs.load + '/' + bs.slots + ' places' });
      }
      r.push({ hdr: true, html: 'Clean crockery · ' + k.cleanFlat + ' flat · ' + k.cleanDeep + ' deep · ' + (k.cleanCups || 0) + ' cups' });
      (k.clean || []).forEach(function (c) {
        r.push({ kind: 'plates', c: c, html: esc(c.matName) + ' ' + (SHAPE_NAME[c.shape] || c.shape).toLowerCase() + ' ' + (c.stars ? pips(c.stars) : '<span class="bad">0' + STAR + ' (worn)</span>'), meta: '×' + c.count });
      });
      r.push({ kind: 'info', html: 'New plates: Stonemason in the garden, new cups: Smelter', meta: 'they go straight into the crockery stock' });
      var pl = k.plan || {};
      r.push({ hdr: true, html: "Cook's kitchen plan" });
      r.push({ kind: 'plan', html: pl.hired ? 'Keep ' + pl.target + ' of every menu dish' : '<span class="dim">No cook hired yet (Staff upgrades)</span>',
        meta: pl.hired ? 'up to ' + pl.maxStar + STAR + ' ingredients · ' + pl.perHour + '/h' : '' });
      var wm = k.warm;
      r.push({ hdr: true, html: 'Warming table' });
      r.push({ kind: 'warm', html: wm.places ? (wm.fire ? 'Fire burning' : 'Fire out') + ' · ' + wm.onTable + '/' + wm.places + ' plates' : '<span class="dim">No warming table yet</span>',
        meta: wm.places ? 'keeps warm ' + wm.hours + ' h' : '' });
      r.push({ kind: 'reheat', html: wm.reheating ? 'Reheating ' + wm.reheating + ' portion' + (wm.reheating === 1 ? '' : 's') : (wm.cold ? wm.cold + ' cold portion' + (wm.cold === 1 ? '' : 's') : 'Nothing cold'),
        meta: wm.reheating ? Math.ceil(wm.reheatLeft) + ' min left' : wm.warmPortions + ' warm' });
      if (k.water) {   // 14.12.2026 water cask, bucket, well and rain barrels
        var wa = k.water, rb = (wa.barrels || []).map(function (x) { return Math.round(x) + '/' + wa.barrelCap; }).join(', ');
        r.push({ hdr: true, html: 'Water' });
        r.push({ kind: 'water', html: 'Water cask ' + wa.tank + ' / ' + wa.tankCap + (wa.tank < 5 ? ' <span class="bad">almost empty</span>' : '') +
          ' &middot; bucket ' + (wa.carry ? Math.round(wa.bucket) + ' / ' + wa.bucketCap : 'at the cask') + ' &middot; well ' + wa.well + ' / ' + wa.wellCap + (rb ? ' &middot; rain barrels ' + rb : '') });
      }
      var B = S.st.batches || [];
      r.push({ hdr: true, html: 'Batches (' + B.length + ')' });
      if (!B.length) r.push({ kind: 'info', html: '<span class="dim">Nothing prepared yet</span>' });
      B.forEach(function (x) {
        r.push({ kind: 'batch', b: x, html: esc(x.name) + ' ' + starsText(x.byStar), meta: x.total + ' · ' + (x.reserved ? '<span class="bad">' + x.reserved + ' reserved</span> · ' : '') + x.free + ' free' + (x.temp ? ' · ' + esc(x.temp) : '') });
      });
      return r;
    },
    detail: function (row) {
      var k = S.st.kitchen;
      if (!row || !k) return '';
      if (row.kind === 'sink') return '<h2>Sink</h2><div class="sub">Clear a table, then wash a whole load at once.</div><div class="facts">One wash takes 1 game minute plus 30 seconds per vessel; a bigger tub takes more per click. Only washing wears plates: every wash costs a little durability, and a plate loses a condition star now and then. A worn-out plate (0 stars) may break in the wash (' + Math.round(k.breakChance * 100) + '%) - never while carrying or eating. Servers wash on their own. You can also activate the sink itself.</div>';
      if (row.kind === 'plates') return '<h2>' + esc(row.c.matName) + ' ' + esc((SHAPE_NAME[row.c.shape] || '').toLowerCase()) + '</h2><div class="sub">Condition ' + row.c.stars + STAR + ' · ' + row.c.count + ' clean</div><div class="facts">Condition stars show how worn the plate is, not the quality of the food. Better stone starts with more stars and lasts longer. Broken plates of a set are replaced after closing time from stone blocks of the same stone; a free clay emergency set always keeps 6 flat and 3 deep plates.</div>';
      if (row.kind === 'barsink') return '<h2>Bar sink</h2><div class="facts">A second basin only for cups, with its own timer: 30 seconds plus 15 seconds per cup, 6 cups per rinse. It is there from the start (a bigger basin is an upgrade); while it works the kitchen sink is free for plates. Cleared cups are put down here, plates at the kitchen sink. Servers use it on their own.</div>';
      if (row.kind === 'makecups') {
        var hc = '<h2>Make cups</h2><div class="sub">1 metal ingot gives 3 cups. Drinks are poured into a cup when served - they are not plated.</div><div class="facts">Metal cups do not shatter. A cup worn down to 0 stars may get dented in the wash and is thrown away; after closing time missing cups of a set are replaced from ingots of the same metal. Six free wooden cups are always kept as an emergency set.</div><hr>';
        (k.cupMaterials || []).forEach(function (m) { hc += '<div class="kv"><span>' + esc(m.name) + ' (' + m.stars + STAR + ')</span><span>' + m.blocks + ' ingots</span></div>'; });
        return hc;
      }
      if (row.kind === 'make') {
        var h = '<h2>Make plates</h2><div class="sub">1 stone block gives 2 plates.</div><hr>';
        (k.materials || []).forEach(function (m) { h += '<div class="kv"><span>' + esc(m.name) + ' (' + m.stars + STAR + ')</span><span>' + m.blocks + ' blocks</span></div>'; });
        return h;
      }
      if (row.kind === 'plan') return "<h2>Kitchen plan</h2><div class=\"facts\">The hired cook keeps this many portions of every dish on the menu card (or fewer, when you set portions on the card) while the restaurant runs - also while you are away. The cook only uses ingredients up to the star limit, so your best ingredients stay for your own cooking. Cooking skill: your level " + (k.plan && k.plan.level ? 'adjusted: ' + k.plan.level : '') + "); stations you have not built are skipped.</div>";
      if (row.kind === 'warm') return '<h2>Warming table</h2><div class="facts">Fully plated hot dishes wait here. A fresh plate stays warm about half an hour on the pass; on the warming table it stays warm as long as the stone plate holds (' + k.warm.hours + ' h) while the fire burns. The fire takes one log from the wood shed per game hour; without wood it goes out and the plates cool down. You can also activate the table itself.</div>';
      if (row.kind === 'reheat') return '<h2>Reheat</h2><div class="facts">A cooled plate is never thrown away. Reheat it in the pot (up to 10 portions, a few game minutes) and it keeps its stars - or serve it cold, which the guest notices: less gold and a little reputation lost. Servers reheat on their own while the restaurant is open.</div>';
      if (row.kind === 'water') return '<h2>Water</h2><div class="facts">Broths, porridge, tea, ale, mead and cider need water from the water cask in the kitchen, and guests can order a glass of Fresh Water (make it at the prep table). Take the bucket at the water cask (or the sink, as long as there is no water cask), fill it at the well or a rain barrel in the garden and pour it into the cask; click the cask once more to put the empty bucket away. Without the bucket the well only fills your watering can. The well recovers over a day; rain barrels fill when it rains and slowly between showers, never in a frost. Bigger buckets, casks and barrels: Garden and Kitchen upgrades.</div>';
      if (row.kind === 'tap') return '<h2>Drink casks</h2><div class="sub">' + S.st.kitchen.taps.built + ' built · ' + S.st.kitchen.taps.free + ' empty</div><div class="facts">Ale, cider, mead and wine come in whole casks. One brew fills one cask, the supplier sells whole casks. Every built cask holds one drink at a time - when it is served empty it is free again. Build more drink casks at the kitchen build table. Drinks in casks do not take room in the warming pass.</div>';
      if (row.kind === 'sup' && row.it.cask) return '<h2>' + esc(row.it.name) + '</h2><div class="sub">' + row.it.star + STAR + ' · ' + row.it.price + ' gold a cask of ' + row.it.portions + ' · ' + row.it.left + ' left</div><div class="facts">A whole cask, ready to pour - a little cheaper per portion than single bottles, still dearer than your own brew. It needs an empty drink cask (' + row.it.free + ' empty). New stock every two days; the better your renown, the better the stars.</div>';
      if (row.kind === 'sup' && row.it.dry) return '<h2>' + esc(row.it.name) + '</h2><div class="sub">' + row.it.star + STAR + ' · ' + row.it.price + ' gold each · ' + row.it.left + ' left</div><div class="facts">Dry goods: spices, baking goods, oil, lemons and cheese that no garden or forest gives you. Food dungeons hold some of them too. They go to the pantry. New stock every two days; the better your renown, the better the stars. Pantry room: ' + row.it.free + '.</div>';
      if (row.kind === 'sup') return '<h2>' + esc(row.it.name) + '</h2><div class="sub">' + row.it.star + STAR + ' · ' + row.it.price + ' gold each · ' + row.it.left + ' left</div><div class="facts">The drinks supplier brings ale, cider, mead and wine ready to pour - dearer than your own, but without brewing and aging casks. Wine and mead for cooking go to the pantry. New stock every two days; the better your renown, the better the stars.' + (row.it.dish ? ' Bought drinks go to the warming pass (' + row.it.free + ' free).' : ' Pantry room: ' + row.it.free + '.') + '</div>';
      if (row.kind === 'ice') return '<h2>Ice cellar</h2><div class="facts">Ice blocks come only from the ice dungeons and go straight into the ice cellar - without one they melt on the way home. Ice cream is made at the ice cream barrel with one block per batch and kept on the cold shelves. Cooling uses one block a day for every 15 cold portions; without ice no new ice cream can be made (nothing stored is lost).</div>';
      if (row.kind === 'batch') { var x = row.b; return '<h2>' + esc(x.name) + '</h2><div class="sub">' + esc(x.where) + '</div><div class="kv"><span>Portions</span><span>' + x.total + '</span></div><div class="kv"><span>Reserved for open orders</span><span>' + x.reserved + '</span></div><div class="kv"><span>Free</span><span>' + x.free + '</span></div>' + (x.temp ? '<div class="kv"><span>Temperature</span><span>' + esc(x.temp) + '</span></div>' : '') + '<div class="facts">One batch, one line - no click per shelf. Taking a portion lowers it by exactly one. Prepared components (mash, sauce, dough) are used by the recipes that need them before the raw ingredients are counted.</div>'; }
      if (row.kind === 'fill') return '<h2>' + esc(row.html) + '</h2><div class="facts">How full this store is. The storerooms fill up visibly as the stock grows.</div>';
      return '';
    },
    actions: function (row) {
      var k = S.st.kitchen;
      if (!row || !k) return [];
      if (row.kind === 'plan') {
        var a = [], p = k.plan || {};
        [0, 3, 5, 10, 20].forEach(function (n) { a.push({ label: 'Keep ' + n + ' portions', meta: n === p.target ? 'current' : '', dis: !p.hired, run: function () { act('cookPlan', { target: n, maxStar: p.maxStar }); } }); });
        [1, 2, 3, 4, 5].forEach(function (n) { a.push({ label: 'Ingredients up to ' + n + STAR, meta: n === p.maxStar ? 'current' : '', dis: !p.hired, run: function () { act('cookPlan', { target: p.target, maxStar: n }); } }); });
        return a;
      }
      if (row.kind === 'warm') return [{ label: k.warm.fire ? 'Put out the fire' : 'Light the fire', meta: k.warm.fire ? '' : '1 log per hour', dis: !k.warm.places, run: function () { act('warmFire'); } }];
      if (row.kind === 'sup') {
        var sa = [], si = row.it;
        (si.cask ? [1, 2, 3] : [1, 5, 10]).forEach(function (n) { sa.push({ label: 'Buy ' + n + (si.cask ? (n === 1 ? ' cask' : ' casks') : ''), meta: n * si.price + ' gold', dis: si.left < n || si.free < n, run: function () { act('supplierBuy', { id: si.id, n: n }); } }); });
        return sa;
      }
      if (row.kind === 'reheat') return [{ label: 'Reheat cold portions', meta: k.warm.cold ? Math.min(k.warm.cold, 10) + ' portions' : 'nothing cold', dis: !k.warm.cold || k.warm.reheating > 0, run: function () { act('reheat'); } }];
      if (row.kind === 'barsink') return [{ label: 'Rinse the cups', meta: k.dirtyCups ? Math.min(k.dirtyCups, k.barSink.slots) + ' cups' : 'nothing waiting', dis: k.barSink.washing || !k.dirtyCups, run: function () { act('washBar'); } }];
      if (row.kind === 'makecups') {
        var ac = [];
        (k.cupMaterials || []).forEach(function (m) { ac.push({ label: m.name + ': 3 cups', meta: m.stars + STAR + ' · ' + m.blocks + ' ingots', dis: !m.blocks, run: function () { act('makePlates', { mat: m.id, shape: 'cup' }); } }); });
        return ac;
      }
      if (row.kind === 'sink') return [{ label: 'Wash the dishes', meta: k.dirty ? Math.min(k.dirty, k.sink.slots) + ' vessels' : 'nothing waiting', dis: k.sink.washing || !k.dirty, run: function () { act('wash'); } }];
      if (row.kind === 'make') {
        var a = [];
        (k.materials || []).forEach(function (m) {
          ['flat', 'deep'].forEach(function (sh) { a.push({ label: m.name + ': 2 ' + sh + ' plates', meta: m.stars + STAR + ' · ' + m.blocks + ' blocks', dis: !m.blocks, run: function () { act('makePlates', { mat: m.id, shape: sh }); } }); });
        });
        return a;
      }
      return [];
    }
  };

  // 14.12.2026 plating table (user): first the plate, then the dish; 15.12.: activating the table plates finished food
  M.plating = {
    rows: function () {
      var P = S.st.plating, r = [];
      if (!P) { r.push({ hdr: true, html: 'Plating table not available.' }); return r; }
      r.push({ hdr: true, html: 'Places' });
      P.places.forEach(function (p) {
        var h = 'Place ' + (p.index + 1) + ': ', meta = '';
        if (!p.plate) { h += '<span class="dim">empty - put a plate on it</span>'; }
        else {
          h += esc(p.matName) + ' ' + p.shape + ' plate ' + pips(p.plateStars);
          if (!p.dish) meta = 'choose the dish';
          else if (p.ready) meta = '<span class="ok">ready to serve</span> ' + esc(p.dishName) + ' ' + pips(p.star) + (p.cold ? ' <span class="bad">cold</span>' : '');
          else meta = esc(p.dishName) + (p.inStock ? ' · <span class="ok">finished - activate the table to plate it</span>' : ' · make it at the stations');
        }
        r.push({ kind: 'place', p: p, html: h, meta: meta });
      });
      return r;
    },
    detail: function (row) {
      if (!row || !row.p) return '';
      var p = row.p;
      return '<h2>Place ' + (p.index + 1) + '</h2><div class="facts">First choose a clean plate (shape, stone, condition), then the dish that goes on it. The dish you choose here is what the kitchen makes: the stations (prep table, pot stove, grill, oven) now offer its steps - cut first, then cook. Outside the opening hours you can choose any dish you know, while the restaurant is open only what guests have ordered. When all parts are done, activate the plating table: the food goes onto the plate (warm portions first) and the place shows "ready to serve". When you take an order to its table, the plated plate goes with it. Serving alone, every dish must be plated first; hired servers plate themselves. Soup, stew and ice cream need a deep plate.</div>';
    },
    actions: function (row) {
      if (!row || !row.p) return [];
      var p = row.p, P = S.st.plating, a = [];
      if (!p.plate) {
        (P.plates || []).filter(function (pl) { return pl.shape !== 'cup'; }).forEach(function (pl) {
          a.push({ label: pl.matName + ' ' + pl.shape + ' plate ' + pl.stars + STAR, meta: '×' + pl.count, run: function () { act('placePlate', { place: p.index, shape: pl.shape, mat: pl.mat, stars: pl.stars }); } });
        });
        if (!a.length) a.push({ label: 'No clean plates - wash the dishes', dis: true, run: function () {} });
        return a;
      }
      if (!p.ready) {   // 15.12.2026: every dish you can cook (restaurant open: only ordered ones); the stations then offer its steps
        var cnt = {}; (P.dishes || []).forEach(function (d) { cnt[d.id] = d.count; });
        (P.choices || []).filter(function (d) { return d.shape === p.shape; }).forEach(function (d) {
          a.push({ label: d.name, meta: (d.id === p.dish ? 'chosen · ' : '') + (cnt[d.id] ? cnt[d.id] + ' finished · ' : '') + (d.ordered ? d.ordered + ' ordered · ' : '') + d.station, run: function () { act('placeDish', { place: p.index, dish: d.id }); } });
        });
        if (!a.length) a.push({ label: P.open ? 'No ordered dish needs a ' + p.shape + ' plate' : 'No dish for a ' + p.shape + ' plate yet', dis: true, run: function () {} });
      }
      a.push({ label: p.ready ? 'Take the food back to the pass' : 'Take the plate away', meta: '', run: function () { act('placeClear', { place: p.index }); } });
      return a;
    }
  };

  M.furnish = {
    rows: function () {
      var r = [], list = S.st.furnish || [];
      if (!list.length) r.push({ hdr: true, html: 'No table places or deco points found in the restaurant layout.' });
      var groups = [['Tables', false], ['Decoration', true]];
      groups.forEach(function (g) {
        var l = list.filter(function (s) { return !!s.deco === g[1]; });
        if (!l.length) return;
        r.push({ hdr: true, html: g[0] });
        l.forEach(function (s) {
          var cur = s.variants.filter(function (v) { return v.id === s.current; })[0];
          r.push({ kind: 'slot', s: s, off: !s.open, html: (s.deco ? 'Deco point ' : 'Place ') + esc(s.id.toUpperCase()) + (s.upper ? ' <span class="badge">upstairs</span>' : ''),
            meta: !s.open ? '🔒 expansion ' + s.stage : (cur ? esc(cur.name) : '<span class="dim">empty</span>') });
        });
      });
      return r;
    },
    detail: function (row) {
      if (!row) return '';
      var s = row.s, h = '<h2>' + (s.deco ? 'Deco point ' : 'Table place ') + esc(s.id.toUpperCase()) + '</h2><div class="sub">' + (s.open ? 'Opened with expansion ' + s.stage : '<span class="lock">🔒 opens with expansion ' + s.stage + '</span>') + (s.upper ? ' · upstairs: only served by servers' : '') + '</div><hr>';
      s.variants.forEach(function (v) {
        h += '<div class="ing"><span class="n">' + esc(v.name) + (v.id === s.current ? ' <span class="badge good">in use</span>' : v.owned ? ' <span class="badge">owned</span>' : '') + '</span><span class="stars">' +
          (v.seats ? v.seats + ' seats' : '') + (v.decor ? ' decor +' + pct(v.decor) : '') + '</span></div>';
      });
      return h + '<div class="facts">Every layout is bought once per place; afterwards you can switch freely.</div>';
    },
    actions: function (row) {
      if (!row || !row.s.open) return [];
      var s = row.s, a = [];
      s.variants.forEach(function (v) {
        if (v.id === s.current) return;
        if (v.owned) a.push({ label: 'Use ' + v.name, meta: v.seats ? v.seats + ' seats' : '', run: function () { act('slotSet', { slot: s.id, variant: v.id }); } });
        else {
          var u = v.upgrade || {}, c = costText(u, false);
          a.push({ label: 'Buy ' + v.name, meta: c, dis: u.status === 'cost' || u.status === 'locked', detail: costHtml(u), run: function () { act('slotBuy', { slot: s.id, variant: v.id }); } });
        }
      });
      if (s.current) a.push({ label: 'Clear this place', meta: 'nothing here', run: function () { act('slotClear', { slot: s.id }); } });
      return a;
    }
  };

  M.design = {
    rows: function () {
      var r = [], d = S.st.design || { slots: [], unlocks: [] };
      if (d.slots.length) r.push({ hdr: true, html: 'Choose per part of the house · decor bonus +' + pct(S.st.decor) });
      d.slots.forEach(function (s) {
        var cur = s.variants.filter(function (v) { return v.id === s.current; })[0];
        r.push({ kind: 'slot', s: s, html: esc(s.name), meta: cur ? esc(cur.name) : '-' });
      });
      if (!d.slots.length) r.push({ hdr: true, html: 'No design variants found in the restaurant layout.' });
      r.push({ hdr: true, html: 'Unlock finishes' });
      d.unlocks.forEach(function (u) { r.push({ kind: 'unlock', u: u, html: esc(u.name) + statusBadge(u), meta: u.status === 'owned' ? '' : costText(u, false), off: u.status === 'locked' }); });
      return r;
    },
    detail: function (row) {
      if (!row) return '';
      if (row.kind === 'unlock') return '<h2>' + esc(row.u.name) + '</h2>' + costHtml(row.u) + '<div class="facts">A finish unlocks this wood or style for every part of the house. Switching later is free.</div>';
      var s = row.s, h = '<h2>' + esc(s.name) + '</h2><hr>';
      s.variants.forEach(function (v) { h += '<div class="ing"><span class="n">' + esc(v.name) + (v.id === s.current ? ' <span class="badge good">in use</span>' : v.unlocked ? '' : ' <span class="badge bad">locked</span>') + '</span><span class="stars">' + (v.decor ? 'decor +' + pct(v.decor) : '') + '</span></div>'; });
      return h;
    },
    actions: function (row) {
      if (!row) return [];
      if (row.kind === 'unlock') {
        var u = row.u;
        if (u.status === 'owned' || u.status === 'building') return [];
        return [{ label: (u.build === 'carpenter' ? 'Order: ' : 'Unlock: ') + u.name, dis: u.status !== 'available', run: function () { act('buy', { id: u.id }); } }];
      }
      var s = row.s, a = [];
      s.variants.forEach(function (v) {
        if (v.id === s.current) return;
        if (v.unlocked) a.push({ label: 'Use ' + v.name, run: function () { act('design', { slot: s.id, variant: v.id }); } });
        else if (v.upgrade) a.push({ label: 'Unlock ' + v.name, meta: costText(v.upgrade, false), dis: v.upgrade.status !== 'available', detail: costHtml(v.upgrade), run: function () { act('buy', { id: v.upgrade.id }); } });
      });
      return a;
    }
  };

  M.build = {
    rows: function () {
      var r = [], b = S.st.build;
      b.categories.forEach(function (c) {
        var down = S.panel === 'cellarbuild';
        var l = b.items.filter(function (u) { return u.category === c.id && (CELLAR_BUILD.indexOf(u.id) >= 0) === down; });
        if (!l.length) return;
        r.push({ hdr: true, html: c.name });
        l.forEach(function (u) { r.push({ kind: 'up', u: u, html: esc(u.name) + statusBadge(u), meta: u.status === 'owned' ? '' : costText(u, false), off: u.status === 'locked' }); });
      });
      return r;
    },
    detail: function (row) {
      if (!row) return '';
      var u = row.u;
      return '<h2>' + esc(u.name) + '</h2><div class="sub">' + statusBadge(u) + '</div><hr>' + costHtml(u) +
        (u.layout && u.build === 'carpenter' ? '<div class="facts">The carpenter finishes the building work while you are away from the restaurant.</div>' : '');
    },
    actions: function (row) {
      if (!row) return [];
      var u = row.u;
      if (u.status === 'owned' || u.status === 'building') return [];
      return [{ label: u.build === 'carpenter' ? 'Hire the carpenter' : 'Build now', meta: u.build === 'carpenter' ? u.hours + ' h' : '', dis: u.status !== 'available', run: function () { act('buy', { id: u.id }); } }];
    }
  };

  // stock overview: one collapsible group per category (everything you have: food, wood, stone, materials)
  var OPEN_GROUPS = {};
  M.stock = {
    rows: function () {
      var groups = {}, order = [], r = [];
      (S.st.pantry || []).forEach(function (p) { if (!groups[p.category]) { groups[p.category] = []; order.push(p.category); } groups[p.category].push(p); });
      order.sort();
      if (!order.length) r.push({ hdr: true, html: 'Your stores are empty.' });
      order.forEach(function (c) {
        var list = groups[c].sort(function (a, b) { return a.name < b.name ? -1 : 1; }), sum = 0;
        list.forEach(function (p) { sum += p.total; });
        var open = !!OPEN_GROUPS[c];
        r.push({ kind: 'grp', cat: c, html: (open ? '▾ ' : '▸ ') + esc(c.charAt(0).toUpperCase() + c.slice(1).replace(/_/g, ' ')) + ' <span class="dim">(' + list.length + ' kinds)</span>', meta: sum });
        if (open) list.forEach(function (p) { r.push({ kind: 'item', p: p, html: '&nbsp;&nbsp;&nbsp;' + ico('ingredients', p.id) + esc(p.name) + (p.legendary ? ' <span class="legend">Legendary ×' + p.legendary + '</span>' : ''), meta: p.total + (p.spoil && p.spoil[0] < 48 ? ' <span class="bad">· ' + spoilTxt(p.spoil) + '</span>' : '') }); });
      });
      return r;
    },
    detail: function (row) {
      if (!row) return '<h2>Stock</h2><div class="sub">Everything in your pantry, wood shed and material chest. Press A on a group to open it.</div>';
      if (row.kind === 'grp') return '<h2>' + esc(row.cat) + '</h2><div class="sub">Press A to ' + (OPEN_GROUPS[row.cat] ? 'close' : 'open') + ' this group.</div>';
      var p = row.p, h = '<h2>' + ico('ingredients', p.id, 'big') + esc(p.name) + '</h2><div class="kv"><span>In stock</span><span>' + p.total + '</span></div>';
      if (p.spoil) h += '<div class="kv"><span>Next to spoil</span><span>' + p.spoil[1] + ' · ' + spoilTxt(p.spoil).replace('spoils ', '') + '</span></div>';
      if (Array.isArray(p.stars)) p.stars.forEach(function (n, i) { if (n) h += '<div class="kv"><span>' + (i + 1) + STAR + '</span><span>' + n + '</span></div>'; });
      if (p.legendary) h += '<div class="kv"><span class="legend">Legendary</span><span class="legend">' + p.legendary + '</span></div><div class="sub">Legendary seeds come only from the forest. Planted, every harvest is ' + STAR + '5.</div>';   // block 6
      return h;
    },
    actions: function (row) {
      if (!row || row.kind !== 'grp') return [];
      return [{ label: OPEN_GROUPS[row.cat] ? 'Close group' : 'Open group', meta: '', run: function () { OPEN_GROUPS[row.cat] = !OPEN_GROUPS[row.cat]; render(); } }];
    }
  };

  M.staff = {
    rows: function () {
      var st = S.st, r = [];
      r.push({ kind: 'info', html: 'Renown: ' + esc(st.rankName) + ' (rank ' + st.rank + ')', meta: Math.round(st.lifetime) + (st.nextRank ? ' / ' + st.nextRank.need : '') });
      r.push({ kind: 'info', html: 'Guests served', meta: st.stats.served + ' · left unhappy ' + st.stats.lost });
      r.push({ kind: 'info', html: 'Gold earned', meta: st.stats.goldEarned });
      if (st.servers && st.servers.length) {
        r.push({ hdr: true, html: 'Servers (one table each at a time)' });
        st.servers.forEach(function (x, i) { r.push({ kind: 'info', html: 'Server ' + (i + 1), meta: x.busy ? esc(x.what) + ' · ' + x.minutes + ' min' : 'free' }); });
      }
      var rc = st.recipes;
      if (rc) {
        r.push({ hdr: true, html: 'Recipe collection' });
        r.push({ kind: 'info', html: 'Recipes you can cook', meta: rc.known + ' / ' + rc.total });
        if (rc.nextLevel) r.push({ kind: 'info', html: 'At Cooking Level ' + rc.nextLevel, meta: '+' + rc.nextCount + ' recipes' });
        (rc.noStation || []).forEach(function (n) { r.push({ kind: 'info', html: 'Needs the ' + esc(n.station), meta: n.count + ' recipes' }); });
        if (rc.scrolls) r.push({ kind: 'info', html: 'Legendary recipe scrolls (boss chests in the dungeons)', meta: rc.scrollsHave + ' / ' + rc.scrolls });
      }
      var LG = st.legends || [];
      if (LG.length) {   // 14.12.2026 legend book: one-time legend dishes
        var nServed = LG.filter(function (x) { return x.served; }).length;
        r.push({ hdr: true, html: 'Legend book (' + nServed + ' / ' + LG.length + ' served)' });
        LG.forEach(function (x) {
          var how = x.served ? '<span class="ok">served ' + x.star + STAR + '</span>' : x.known ? 'recipe known · first serving: +' + x.gold + ' gold, +' + x.rep + ' rep' :
            x.story ? '<span class="dim">end of the forest story</span>' : '<span class="dim">needs ' + esc(x.keys.join(' or ')) + '</span>';
          r.push({ kind: 'info', html: (x.known || x.served ? esc(x.name) : '<span class="dim">??? (' + esc(x.keys.length ? x.keys[0] : 'Willa') + ')</span>'), meta: how });
        });
      }
      var SP = st.staffPool;   // 15.12.2026 named staff: who works here, who applies today (hire in conversation with them)
      if (SP) {
        r.push({ hdr: true, html: 'Staff (' + Math.round(SP.wagePerHour) + ' gold per working hour from the cash box' + (SP.paid ? ', ' + SP.paid + ' paid so far' : '') + ')' });
        if (SP.owed > 0) r.push({ kind: 'info', html: '<span class="bad">Wages owed (cash box empty)</span>', meta: SP.owed + ' gold' });
        var line = function (p) { var s = []; for (var k in p.stars) s.push(k.replace('st_', '') + ' ' + p.stars[k] + STAR); return s.join(' · '); };
        r.push({ kind: 'info', html: 'Cooks', meta: SP.hired.filter(function (p) { return p.role === 'cook'; }).length + ' / ' + SP.cookSlots });
        r.push({ kind: 'info', html: 'Servers', meta: SP.hired.filter(function (p) { return p.role === 'server'; }).length + ' / ' + SP.serverSlots });
        SP.hired.forEach(function (p) { r.push({ kind: 'info', html: esc(p.name) + ' <span class="dim">(' + esc(p.rank) + ' ' + esc(p.role) + ')</span>', meta: line(p) }); });
        if (SP.applicants.length) {
          r.push({ hdr: true, html: 'Looking for work today (talk to them in the dining room)' });
          SP.applicants.forEach(function (p) { r.push({ kind: 'info', html: esc(p.name) + ' <span class="dim">(' + esc(p.rank) + ' ' + esc(p.role) + ', ' + p.hireGold + ' gold to hire, ' + Math.round(p.wagePerHour) + ' gold/h)</span>', meta: line(p) }); });
        }
      }
      if (st.builds.length) r.push({ hdr: true, html: 'Carpenter at work' });
      st.builds.forEach(function (b) { r.push({ kind: 'info', html: esc(b.name), meta: b.waiting ? 'finished when you leave' : hours(b.readyIn) }); });
      r.push({ hdr: true, html: 'Recent events' });
      (st.log || []).forEach(function (l) { r.push({ kind: 'info', html: '<span class="logline">' + esc(l) + '</span>' }); });
      return r;
    },
    detail: function () {
      var st = S.st;
      return '<h2>Status</h2><div class="kv"><span>Reputation</span><span>' + Math.round(st.reputation) + ' to spend</span></div><div class="kv"><span>Renown</span><span>' + Math.round(st.lifetime) + ' earned in total</span></div>' +
        '<div class="kv"><span>Seats</span><span>' + st.seats.active + '</span></div><div class="kv"><span>Decor</span><span>+' + pct(st.decor) + ' gold</span></div>';
    },
    actions: function () { return []; }
  };

  // block 7: the skill tree "Lumi's Lessons" can be viewed from the book (learning only through Lumi)
  M.skills = {
    rows: function () { return [{ kind: 'info', html: "Open Lumi's Lessons (skill tree)", meta: '' }]; },
    detail: function () { return "<h2>Lumi's Lessons</h2><div class=\"sub\">Your skills, their rings and what they need. To learn a skill, talk to Lumi: \"I want to learn something.\"</div>"; },
    actions: function () { return [{ label: 'Open the skill tree', meta: '', run: function () { act('openSkills'); } }]; }
  };

  // 14.12.2026 cellar board (own place in the cellar): drinks supplier, ice cellar, storeroom fill levels
  M.cellar = {
    rows: function () {
      var k = S.st.kitchen, r = [];
      if (!k) { r.push({ hdr: true, html: 'Cellar data not available.' }); return r; }
      if (k.supplier) {   // 14.12.2026 drinks supplier
        var su = k.supplier;
        r.push({ hdr: true, html: 'Drinks supplier · new stock in ' + Math.ceil(su.restockIn) + ' h' });
        (su.items || []).forEach(function (it) {
          if (it.dry) return;   // 21.12.2026: dry goods get their own section
          r.push({ kind: 'sup', it: it, html: esc(it.name) + ' ' + pips(it.star) + (it.cask ? ' <span class="dim">(cask of ' + it.portions + ')</span>' : it.dish ? '' : ' <span class="dim">(for cooking)</span>'),
            meta: it.left ? it.price + ' gold' + (it.cask ? ' a cask · ' + it.left + (it.left === 1 ? ' cask' : ' casks') : ' · ' + it.left) + ' left' : '<span class="bad">sold out</span>' });
        });
        if (k.taps) {   // 19.12.2026 drink casks: one row per built cask, full or empty
          (k.taps.casks || []).forEach(function (c) { r.push({ kind: 'tap', c: c, html: 'Drink cask: ' + esc(c.name) + ' ' + pips(c.star), meta: c.left + ' / ' + c.of + ' portions' }); });
          var brewing = k.taps.busy - (k.taps.casks || []).length;
          for (var b = 0; b < brewing; b++) r.push({ kind: 'tap', html: 'Drink cask <span class="dim">(waiting for a brew)</span>', meta: 'reserved' });
          for (var e = 0; e < k.taps.free; e++) r.push({ kind: 'tap', html: '<span class="dim">Empty drink cask</span>', meta: 'free' });
        }
        // 21.12.2026: spices, baking goods, oil, lemons, cheese - what no garden or forest gives (also found in the food dungeons)
        var dry = (su.items || []).filter(function (it) { return it.dry; });
        if (dry.length) {
          r.push({ hdr: true, html: 'Dry goods · new stock in ' + Math.ceil(su.restockIn) + ' h' });
          dry.forEach(function (it) { r.push({ kind: 'sup', it: it, html: esc(it.name) + ' ' + pips(it.star), meta: it.left ? it.price + ' gold · ' + it.left + ' left' : '<span class="bad">sold out</span>' }); });
        }
      }
      r.push({ hdr: true, html: 'Ice cellar' });
      r.push({ kind: 'ice', html: k.ice.capacity ? 'Ice blocks ' + k.ice.blocks + ' / ' + k.ice.capacity + (k.ice.short ? ' <span class="bad">out of ice</span>' : '') : '<span class="dim">No ice cellar yet - dungeon ice melts</span>',
        meta: k.cold.capacity ? 'cold shelves ' + k.cold.used + '/' + k.cold.capacity : '' });
      r.push({ hdr: true, html: 'Storerooms' });
      var names = { pantry: 'Pantry', dishes: 'Warming pass', wood: 'Wood shed', ore: 'Ore store', stone: 'Stone yard', ice: 'Ice cellar (ice)', cold: 'Ice cellar (cold shelves)', crockery: 'Crockery shelf' };
      Object.keys(names).forEach(function (id) { r.push({ kind: 'fill', html: names[id], meta: bar(k.fill[id]) }); });
      return r;
    },
    detail: function (row) { return M.kitchen.detail(row); },
    actions: function (row) { return M.kitchen.actions(row); }
  };

  // 14.12.2026 user: no kitchen/cellar boards - every device has its own small page with only its own lines:
  // wash tub (sink + bar sink + crockery), warming table, ice cellar hatch (ice + prepared batches), drinks delivery by the
  // cellar door, cook's plan (from the pot stove's cookbook). Storeroom fill levels are part of the ledger's stock (inventory).
  function sections(rows, want) {
    var out = [], on = false;
    rows.forEach(function (r) {
      if (r.hdr) on = want.some(function (w) { return String(r.html).indexOf(w) === 0; });
      if (on) out.push(r);
    });
    return out;
  }
  function devicePage(src, want, empty) {
    return {
      rows: function () { var r = sections(src.rows(), want); return r.length ? r : [{ hdr: true, html: empty }]; },
      detail: function (row) { return M.kitchen.detail(row); },
      actions: function (row) { return M.kitchen.actions(row); }
    };
  }
  M.sink = devicePage(M.kitchen, ['Sink', 'Clean crockery'], 'Kitchen data not available.');
  M.warm = devicePage(M.kitchen, ['Warming table'], 'Kitchen data not available.');
  M.cookplan = devicePage(M.kitchen, ["Cook's kitchen plan"], 'Kitchen data not available.');
  M.supplier = devicePage(M.cellar, ['Drinks supplier', 'Dry goods'], 'The supplier has nothing for you yet.');
  M.icecellar = {
    rows: function () { var r = sections(M.cellar.rows(), ['Ice cellar']).concat(sections(M.kitchen.rows(), ['Batches'])); return r.length ? r : [{ hdr: true, html: 'Kitchen data not available.' }]; },
    detail: function (row) { return M.kitchen.detail(row); },
    actions: function (row) { return M.kitchen.actions(row); }
  };
  (function () {   // storerooms -> ledger stock
    var base = M.stock.rows, bdet = M.stock.detail, bact = M.stock.actions;
    M.stock.rows = function () { return base().concat(sections(M.cellar.rows(), ['Storerooms'])); };
    M.stock.detail = function (row) { return row && row.kind === 'fill' ? M.kitchen.detail(row) : bdet(row); };
    M.stock.actions = function (row) { return row && row.kind === 'fill' ? [] : bact(row); };
  })();

  // ------------------------------------------------------------------------------------------ rendering
  function model() { return M[S.tab] || M.orders; }
  function curRow() { var r = model().rows()[S.row]; return r && !r.hdr ? r : null; }
  function selectable(rows) { var l = []; rows.forEach(function (r, i) { if (!r.hdr) l.push(i); }); return l; }

  function render() {
    if (!S.open || !S.st) return;
    var st = S.st;
    $('level').innerHTML = 'Reputation <b class="st">' + Math.round(st.reputation) + '</b> · ' + esc(st.rankName);
    $('money').innerHTML = 'Gold <b>' + st.gold + '</b>' + (st.hasCashBox ? ' · Cash box <b>' + st.cashBox + '</b>' : '');
    $('title').textContent = PANEL_TITLE[S.panel] || 'Restaurant Ledger';
    var th = '';
    visTabs().forEach(function (t) {
      var extra = t.id === 'orders' && st.orders.length ? ' (' + st.orders.filter(function (o) { return o.phase === 'waiting'; }).length + ')' : '';
      th += '<div class="tab' + (S.tab === t.id ? ' sel' : '') + '" data-tab="' + t.id + '">' + esc(t.name + extra) + '</div>';
    });
    $('tabs').innerHTML = th;
    $('tabs').style.display = visTabs().length ? '' : 'none';
    on('[data-tab]', 'click', function () { setTab(this.getAttribute('data-tab')); });

    var m = model(), rows = m.rows(), sel = selectable(rows);
    if (sel.length && sel.indexOf(S.row) < 0) S.row = sel[0];
    var row = rows[S.row] && !rows[S.row].hdr ? rows[S.row] : null, acts = m.actions(row);   // a list of only headers has no selectable row
    S.act = clamp(S.act, 0, Math.max(0, acts.length - 1));
    if (!acts.length) S.col = 0;
    var h = '<div class="col' + (S.col === 0 ? '' : ' inactive') + '" style="flex:1 1 50vw"><div class="list" id="rowList">';
    rows.forEach(function (r, i) {
      if (r.hdr) { h += '<div class="hdr">' + r.html + '</div>'; return; }
      h += '<div class="row' + (i === S.row ? ' sel' : '') + (r.off ? ' off' : '') + '" data-row="' + i + '"><span class="grow">' + r.html + '</span><span class="meta">' + (r.meta == null ? '' : r.meta) + '</span></div>';
    });
    h += '</div></div>';
    var a = acts[S.act];
    h += '<div class="col' + (S.col === 1 ? '' : ' inactive') + '" style="flex:0 0 34vw"><div class="detail scroll" style="flex:1">' + m.detail(row) + (S.col === 1 && a && a.detail ? '<hr>' + a.detail : '') + '</div>';
    h += '<div class="list" style="flex:0 0 auto;max-height:34vh">';
    acts.forEach(function (x, i) { h += '<div class="act' + (S.col === 1 && i === S.act ? ' sel' : '') + (x.dis ? ' dis' : '') + '" data-act="' + i + '"><span class="grow">' + esc(x.label) + '</span><span class="meta">' + esc(x.meta || '') + '</span></div>'; });
    h += '</div></div>';
    $('main').innerHTML = h;
    on('[data-row]', 'click', function () { var i = +this.getAttribute('data-row'); if (S.row === i && S.col === 0) { S.col = 1; S.act = 0; } else { S.row = i; S.col = 0; } sound('select'); render(); });
    on('[data-act]', 'click', function () { S.col = 1; S.act = +this.getAttribute('data-act'); runAction(); });
    var el = document.querySelector('#rowList .row.sel'); if (el) el.scrollIntoView({ block: 'nearest' });
    var g = S.device === 'gamepad';
    var tabsKey = visTabs().length > 0;
    $('footer').innerHTML = (g ? '<span><b>A</b> select</span><span><b>B</b> back</span>' + (tabsKey ? '<span><b>RS ◀▶</b> tabs</span>' : '') + '<span><b>X</b> quick action</span><span><b>View</b> help</span>'
      : '<span><b>Enter</b> select</span><span><b>Insert</b> back</span>' + (tabsKey ? '<span><b>Q/E</b> tabs</span>' : '') + '<span><b>F</b> quick action</span><span><b>Esc</b> close</span><span><b>H</b> help</span>');
    $('overlay').innerHTML = S.help ? '<div class="overlay"><div class="box"><h3>Restaurant Ledger</h3><div class="body"><div class="helpgrid">' +
      '<b>Orders</b><span>Take orders at the pass and carry them to the guests (walk up to them). Servers do it for you once hired.</span>' +
      '<b>Menu Board</b><span>Which dishes guests can order; stars served per dish.</span>' +
      '<b>Plating Table</b><span>Put a plate on a place, choose the dish - it is plated as soon as a portion is ready.</span>' +
      '<b>Kitchen &amp; Cellar</b><span>Sink and crockery, plates from stone, ice cellar, how full the stores are.</span>' +
      '<b>Furnish</b><span>Every table place and deco point has several layouts. Buy one per place, then switch freely.</span>' +
      '<b>Design</b><span>Wood of floor, walls, beams, tables, chairs and counter - each on its own.</span>' +
      '<b>Expand &amp; Build</b><span>Expansions open more room (walls come down while you are away), kitchen stations, storage, staff.</span>' +
      '</div></div><div class="foot">' + (g ? 'B' : 'Insert / H') + ' closes this help</div></div></div>' : '';
  }

  function setTab(t) { if (t === S.tab) return; S.tab = t; S.row = 0; S.col = 0; S.act = 0; sound('tab'); render(); }

  function runAction() {
    var m = model(), acts = m.actions(curRow()), a = acts[S.act];
    if (!a) return;
    if (a.dis) { sound('error'); if (a.detail) toast('Not possible yet.'); return; }
    a.run();
  }

  // ------------------------------------------------------------------------------------------ input
  var held = {}, timers = {};
  function move(d) {
    if (S.col === 0) {
      var sel = selectable(model().rows()), i = sel.indexOf(S.row);
      if (!sel.length) return;
      i = clamp(i + d, 0, sel.length - 1);
      if (sel[i] !== S.row) { S.row = sel[i]; S.act = 0; sound('select'); }
    } else {
      var n = model().actions(curRow()).length;
      var na = clamp(S.act + d, 0, Math.max(0, n - 1));
      if (na !== S.act) { S.act = na; sound('select'); }
    }
    render();
  }
  function handle(a) {
    if (!S.open) return;
    if (S.help) { if (a === 'back' || a === 'help' || a === 'close' || a === 'accept') { S.help = false; render(); } return; }
    switch (a) {
      case 'up': move(-1); break;
      case 'down': move(1); break;
      case 'right': case 'accept':
        if (S.col === 0) { if (model().actions(curRow()).length) { S.col = 1; S.act = 0; sound('select'); render(); } }
        else if (a === 'accept') runAction();
        break;
      case 'left': case 'back':
        if (S.col === 1) { S.col = 0; sound('back'); render(); }
        else if (a === 'back') close();
        break;
      case 'tabPrev': case 'tabNext':
        var VT = visTabs();
        if (!VT.length) break;   // single station panel: no tabs
        var i = 0; VT.forEach(function (t, k) { if (t.id === S.tab) i = k; });
        i = (i + (a === 'tabNext' ? 1 : VT.length - 1)) % VT.length; setTab(VT[i].id); break;
      case 'autofill':
        var acts = model().actions(curRow()); if (acts.length) { S.col = 1; S.act = 0; runAction(); } break;
      case 'help': S.help = true; render(); break;
      case 'close': close(); break;
      case 'scrollUp': case 'scrollDown': var el = document.querySelector('.detail'); if (el) el.scrollTop += a === "scrollUp" ? -150 : 150; break;
    }
  }
  function close() { sound('back'); call('dis_ledger_close', {}); }

  function input(action, pressed, device) {
    if (device && device !== S.device) setDevice(device);
    var rep = action === 'up' || action === 'down' || action === 'scrollUp' || action === 'scrollDown';
    if (!pressed) { held[action] = false; clearTimeout(timers[action]); clearInterval(timers[action]); return; }
    if (rep && held[action]) return;
    held[action] = true;
    handle(action);
    if (rep) timers[action] = setTimeout(function () { timers[action] = setInterval(function () { if (held[action]) handle(action); }, REPEAT_RATE); }, REPEAT_DELAY);
  }

  // 11.12. perf 2 / input fix: a direction held while the ledger closed kept repeating forever in the hidden page
  // (the release never arrives) - every timer stops on close and when the page loses focus
  function releaseAll() { for (var k in timers) { clearTimeout(timers[k]); clearInterval(timers[k]); } timers = {}; held = {}; }

  function fade(cb) {
    var f = $('fade'); f.className = 'on'; S.busy = true;
    setTimeout(function () { f.className = ''; S.busy = false; if (cb) cb(); }, FADE_MS);
  }

  function receive(type, p) {
    // 10.12.: the page starts invisible (class 'boot') so nothing flashes while Prisma creates the view at game start
    if (/\.init$/.test(type)) document.body.classList.remove('boot');
    try {
      if (type === 'ledger.init') {
        S.st = p; S.open = true; S.help = false;
        if (p.input && p.input.device) setDevice(p.input.device);
        S.panel = p.panel || 'all';
        if (p.focusTab) { S.tab = p.focusTab; S.row = 0; S.col = 0; S.act = 0; }
        if (PANEL_TABS[S.panel]) { if (PANEL_TABS[S.panel].indexOf(S.tab) < 0) S.tab = PANEL_TABS[S.panel][0]; }
        else S.tab = (S.panel === 'architect' || S.panel === 'cellarbuild') ? 'build' : S.panel;
        if (p.focusGuest) {
          var rows = M.orders.rows();
          for (var i = 0; i < rows.length; i++) if (rows[i].o && rows[i].o.id === p.focusGuest) { S.tab = 'orders'; S.row = i; S.col = 1; S.act = 0; }
        }
        $('wrap').className = 'open'; render();
      } else if (type === 'ledger.state') { if (S.open) { S.st = p; render(); } }
      else if (type === 'ledger.result') {
        S.st = p.state || S.st;
        var r = p.result || {}, msgs = r.messages || [];
        var show = function () { if (msgs.length) toast(msgs.join(' '), r.ok); render(); };
        if (r.ok && r.fade) fade(show); else show();
      } else if (type === 'ledger.close') { S.open = false; releaseAll(); $('wrap').className = ''; }
    } catch (e) { log('receive ' + type + ' failed: ' + e); }
  }

  window.DIS = { receive: receive, input: input };
  window.addEventListener('blur', releaseAll);
  document.addEventListener('contextmenu', function (e) { e.preventDefault(); handle('back'); });
  document.addEventListener('wheel', function (e) { handle(e.deltaY > 0 ? 'down' : 'up'); });
  document.addEventListener('DOMContentLoaded', function () {
    $('btnHelp').addEventListener('click', function () { S.help = !S.help; render(); });
    $('btnClose').addEventListener('click', close);
  });
  if (document.readyState !== 'loading') { $('btnHelp').addEventListener('click', function () { S.help = !S.help; render(); }); $('btnClose').addEventListener('click', close); }
  call('dis_ledger_ready', {});
})();
