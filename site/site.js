// reMarkablyLocal web site: the library and pairing, in one page. Our own code, no libraries.
// Everything shown comes from /site/api/*; text from the library is always set as text, never as HTML.
'use strict';

// ---- small helpers ----

const SVG = 'http://www.w3.org/2000/svg';
const ICONS = {
  home: 'M3 10.5 12 3l9 7.5V21h-6v-6H9v6H3z',
  files: 'M3 6.5h7l2 2h9V20H3zM3 6.5V4h7l2 2.5',
  star: 'm12 3.5 2.6 5.3 5.9.9-4.3 4.1 1 5.8-5.2-2.8-5.2 2.8 1-5.8-4.3-4.1 5.9-.9z',
  trash: 'M4 6.5h16M9.5 6.5V4h5v2.5M6 6.5 7 21h10l1-14.5M10 10.5v7M14 10.5v7',
  search: 'M10.5 17a6.5 6.5 0 1 0 0-13 6.5 6.5 0 0 0 0 13zM15.5 15.5 21 21',
  tablet: 'M5.5 2.5h13v19h-13zM5.5 18h13',
  desktop: 'M2.5 4h19v12.5h-19zM8 20.5h8M12 16.5v4',
  signout: 'M14 4h6v16h-6M10 8l-4 4 4 4M6 12h10',
  folder: 'M2.5 5.5h7l2 2h10V19h-19z',
  notebook: 'M5 2.5h14v19H5zM8.5 2.5v19M11.5 7h5',
  pdf: 'M6 2.5h9l4 4v15H6zM15 2.5v4h4M9 13h6M9 16.5h6',
  epub: 'M5 3.5h6a2 2 0 0 1 2 2v15a2 2 0 0 0-2-2H5zM19 3.5h-6M19 3.5v15h-6',
  sidebar: 'M3 4.5h18v15H3zM9 4.5v15',
  back: 'M12 21a9 9 0 1 0 0-18 9 9 0 0 0 0 18zM12.5 8.5 9 12l3.5 3.5M9 12h7',
  close: 'M6 6l12 12M18 6 6 18',
  minus: 'M10.5 17a6.5 6.5 0 1 0 0-13 6.5 6.5 0 0 0 0 13zM15.5 15.5 21 21M7.5 10.5h6',
  plus: 'M10.5 17a6.5 6.5 0 1 0 0-13 6.5 6.5 0 0 0 0 13zM15.5 15.5 21 21M7.5 10.5h6M10.5 7.5v6',
  reset: 'M4 12a8 8 0 1 0 2.4-5.7M4 4v4.5h4.5',
  sort: 'M7 4v16M3.5 16.5 7 20l3.5-3.5M17 20V4M13.5 7.5 17 4l3.5 3.5',
  plusPlain: 'M12 5v14M5 12h14',
  open: 'M14 4h6v6M20 4l-9 9M18 14v6H4V6h6',
  chevron: 'm9 6 6 6-6 6',
  more: 'M5 12h.01M12 12h.01M19 12h.01',
  newFolder: 'M2.5 5.5h7l2 2h10V19h-19zM12 10v6M9 13h6',
  upload: 'M12 15V4M7.5 8.5 12 4l4.5 4.5M4 15v5h16v-5',
  rename: 'M4 20h4L19.5 8.5l-4-4L4 16zM13.5 6.5l4 4',
  restore: 'M4 12a8 8 0 1 0 2.4-5.7M4 4v4.5h4.5',
};

function icon(name) {
  const svg = document.createElementNS(SVG, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('class', 'icon');
  svg.setAttribute('aria-hidden', 'true');
  const path = document.createElementNS(SVG, 'path');
  path.setAttribute('d', ICONS[name]);
  svg.append(path);
  return svg;
}

/** h('a.button.primary', { href: '/x', onclick }, 'text', child) */
function h(spec, attrs = {}, ...children) {
  const [tag, ...classes] = spec.split('.');
  const el = document.createElement(tag || 'div');
  if (classes.length) el.className = classes.join(' ');
  for (const [key, value] of Object.entries(attrs ?? {})) {
    if (value === undefined || value === null || value === false) continue;
    if (key.startsWith('on')) el.addEventListener(key.slice(2), value);
    else if (key === 'dataset') Object.assign(el.dataset, value);
    else el.setAttribute(key, value === true ? '' : String(value));
  }
  for (const child of children.flat()) {
    if (child === undefined || child === null || child === false) continue;
    el.append(child instanceof Node ? child : document.createTextNode(String(child)));
  }
  return el;
}

async function api(action, body) {
  const reply = await fetch(`/site/api/${action}`, body === undefined ? {} : {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
  });
  const text = await reply.text();
  let data;
  try { data = JSON.parse(text); } catch { data = { message: text }; }
  if (reply.status === 401 && action !== 'login') { state.signedIn = false; render(); }
  if (!reply.ok) throw new Error(typeof data === 'string' ? data : data.message || text || reply.statusText);
  return data;
}

function toast(message) {
  document.querySelector('.toast')?.remove(); // one at a time
  const el = h('div.toast', { role: 'status' }, message);
  document.body.append(el);
  setTimeout(() => el.remove(), 3500);
}

const dateFormat = new Intl.DateTimeFormat(undefined, { year: 'numeric', month: 'short', day: 'numeric' });
const longDate = new Intl.DateTimeFormat(undefined, { year: 'numeric', month: 'long', day: 'numeric' });
const showDate = (ms, format = dateFormat) => (ms ? format.format(new Date(ms)) : '');
const plural = (n, one, many) => `${n} ${n === 1 ? one : many}`;
const count = (item) => (item.kind === 'folder' ? plural(item.pages, 'item', 'items') : plural(item.pages, 'page', 'pages'));

// ---- state and routing ----

const state = { signedIn: false, passwordSet: true, items: null, devices: [], waiting: 0, collapsed: false, sort: 'name' };
const app = document.getElementById('app');

function go(path) {
  if (location.pathname + location.search !== path) history.pushState(null, '', path);
  render();
}
window.addEventListener('popstate', render);
document.addEventListener('click', (event) => {
  const a = event.target.closest('a[href^="/"]');
  if (!a || a.target || event.ctrlKey || event.metaKey || event.shiftKey || event.button !== 0) return;
  if (a.getAttribute('href').startsWith('/site/')) return; // files: let the browser open them
  event.preventDefault();
  go(a.getAttribute('href'));
});

async function loadState() {
  Object.assign(state, await api('state'));
}

async function loadLibrary(force = false) {
  if (state.items && !force) return state.items;
  state.items = (await api('library')).items;
  return state.items;
}

let rendering = 0;
async function render() {
  const ticket = ++rendering;
  const path = location.pathname;
  try {
    if (!state.signedIn) return showLogin();
    let view;
    if (path.startsWith('/device') || path === '/pair') view = await devicesView(path);
    else if (path.startsWith('/document/')) view = await documentView(decodeURIComponent(path.slice(10)));
    else view = await libraryView(path);
    if (ticket !== rendering) return;
    app.replaceChildren(shell(view));
    document.title = `${view.title} · reMarkablyLocal`;
    view.mounted?.();
  } catch (error) {
    if (ticket !== rendering || !state.signedIn) return;
    app.replaceChildren(shell({ title: 'Error', top: [h('span.title', {}, 'Something went wrong')],
      body: h('div.scroll', {}, h('p.empty', {}, error.message)) }));
  }
}

// ---- sign in ----

function mark() {
  const svg = document.createElementNS(SVG, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('class', 'mark');
  const path = document.createElementNS(SVG, 'path');
  // our own mark: a page with a pen stroke
  path.setAttribute('d', 'M5 3h10l4 4v14H5zM8 15c2-3 3.5-3 4.5-1s2.5 2 3.5-1');
  path.setAttribute('fill', 'none');
  path.setAttribute('stroke', 'currentColor');
  path.setAttribute('stroke-width', '1.8');
  path.setAttribute('stroke-linecap', 'round');
  path.setAttribute('stroke-linejoin', 'round');
  svg.append(path);
  return svg;
}
const wordmark = () => h('a.wordmark', { href: '/' }, mark(), h('span', {}, 'reMarkably', h('i', {}, 'Local')));

function showLogin() {
  document.title = 'Sign in · reMarkablyLocal';
  if (!state.passwordSet) {
    app.replaceChildren(h('div.login', {}, h('form', {},
      wordmark(), h('h1', {}, 'Set a password first'),
      h('p', {}, 'The web site needs a password. Set one on the server machine, in the server folder:'),
      h('pre', {}, 'node src/main.ts password'),
      h('p', {}, 'Then reload this page.'))));
    return;
  }
  const error = h('div.error', { role: 'alert' });
  const input = h('input', { type: 'password', name: 'password', autocomplete: 'current-password', required: true, autofocus: true });
  const submit = h('button.button.primary', { type: 'submit' }, 'Continue');
  const form = h('form', {
    onsubmit: async (event) => {
      event.preventDefault();
      submit.disabled = true;
      error.textContent = '';
      try {
        await api('login', { password: input.value });
        await loadState();
        render();
      } catch (e) {
        error.textContent = e.message;
        submit.disabled = false;
        input.select();
      }
    },
  }, wordmark(), h('h1', {}, 'Log in'), h('p', {}, 'Enter the password of your server to continue.'),
  h('label.field', {}, h('span', {}, 'Password'), input), submit, error);
  app.replaceChildren(h('div.login', {}, form));
  input.focus();
}

// ---- the frame: sidebar and content ----

function shell(view) {
  const path = location.pathname;
  const link = (href, iconName, label, active) =>
    h('a', { href, class: active ? 'active' : undefined, 'aria-current': active ? 'page' : undefined }, icon(iconName), label);
  const recents = (state.items ?? []).filter((i) => i.kind !== 'folder' && i.parent !== 'trash')
    .sort((a, b) => Math.max(b.opened, b.modified) - Math.max(a.opened, a.modified)).slice(0, 5);
  const search = h('input', {
    type: 'search', placeholder: 'Search', 'aria-label': 'Search your files',
    value: new URLSearchParams(location.search).get('q') ?? '',
    onkeydown: (event) => { if (event.key === 'Enter') go(`/myfiles?q=${encodeURIComponent(search.value.trim())}`); },
  });
  const sidebar = h('aside.sidebar', {},
    h('div.brand', {}, wordmark(),
      h('button.icon-button', { title: 'Hide the side bar', 'aria-label': 'Hide the side bar', onclick: toggleSidebar }, icon('sidebar'))),
    h('div.search', {}, icon('search'), search),
    h('nav.nav', { 'aria-label': 'Library' },
      link('/', 'home', 'Home', path === '/'),
      link('/myfiles', 'files', 'My files', path === '/myfiles' || path.startsWith('/folder/')),
      link('/favorites', 'star', 'Favorites', path === '/favorites'),
      link('/trash', 'trash', 'Trash', path === '/trash')),
    recents.length ? h('div.nav-label', {}, 'Recents') : null,
    h('nav.nav', { 'aria-label': 'Recent documents' }, recents.map((item) =>
      h('a.recent', { href: `/document/${item.id}`, class: path === `/document/${item.id}` ? 'recent active' : 'recent' },
        icon(item.kind === 'pdf' ? 'pdf' : item.kind === 'epub' ? 'epub' : 'notebook'), h('span', {}, item.name)))),
    h('div.spacer'),
    h('div.nav-label', {}, 'Account'),
    h('nav.nav', { 'aria-label': 'Account' },
      link('/device/remarkable', 'tablet', 'Devices and apps', path.startsWith('/device') || path === '/pair'),
      h('a', { href: '#', onclick: signOut }, icon('signout'), 'Sign out')));
  const toggle = state.collapsed || innerWidth <= 800
    ? h('button.icon-button', { title: 'Show the side bar', 'aria-label': 'Show the side bar', onclick: toggleSidebar }, icon('sidebar'))
    : null;
  const content = h('main.content', { class: view.account ? 'content account' : 'content' },
    h('header.topbar', {}, toggle, ...(view.top ?? [])), view.body);
  return h('div.shell', { class: `shell${state.collapsed ? ' collapsed' : ''}${state.open ? ' open' : ''}` }, sidebar, content);
}

function toggleSidebar() {
  if (innerWidth <= 800) state.open = !state.open;
  else state.collapsed = !state.collapsed;
  render();
}

async function signOut(event) {
  event.preventDefault();
  await api('logout', {}).catch(() => {});
  Object.assign(state, { signedIn: false, items: null });
  history.pushState(null, '', '/');
  render();
}

// ---- changing files ----

/** Reads the library again and redraws where we are, without jumping to the top. */
async function refresh() {
  const top = document.querySelector('.content .scroll')?.scrollTop ?? 0;
  await loadLibrary(true);
  await render();
  const scroll = document.querySelector('.content .scroll');
  if (scroll) scroll.scrollTop = top;
}

/** One change to one item; `then` says where to go afterwards. */
async function change(item, action, body, message, then) {
  await api(`documents/${item.id}/${action}`, body);
  toast(message);
  if (then) history.pushState(null, '', then);
  await refresh();
}

/** A window with a title, some fields and two buttons. `submit` may throw: the message is shown in it. */
function dialog(title, fields, label, submit) {
  const error = h('div.error', { role: 'alert' });
  const ok = h('button.button.primary', { type: 'submit' }, label);
  const el = h('dialog.dialog', { 'aria-label': title, onclose: () => el.remove() }, h('form', {
    onsubmit: async (event) => {
      event.preventDefault();
      ok.disabled = true;
      error.textContent = '';
      try {
        await submit();
        el.close();
      } catch (e) {
        error.textContent = e.message;
        ok.disabled = false;
      }
    },
  }, h('h2', {}, title), fields, error,
  h('div.buttons', {}, h('button.button', { type: 'button', onclick: () => el.close() }, 'Cancel'), ok)));
  document.body.append(el);
  el.showModal();
}

function renameDialog(item) {
  const input = h('input', { value: item.name, maxlength: 200, required: true, 'aria-label': 'Name' });
  dialog('Rename', h('div.field', {}, input), 'Rename',
    () => change(item, 'rename', { name: input.value }, 'Renamed.'));
  input.select();
}

function moveDialog(item) {
  const folders = state.items.filter((i) => i.kind === 'folder' && i.parent !== 'trash' && !isInTrash(state.items, i));
  const choices = [];
  const choice = (id, name, depth) => {
    const input = h('input', { type: 'radio', name: 'folder', value: id, required: true, disabled: id === item.parent });
    const label = h('label.choice', {}, input, icon('folder'), h('span', {}, name), id === item.parent ? h('em', {}, 'here now') : null);
    label.style.paddingLeft = `${8 + depth * 20}px`;
    choices.push(label);
  };
  // the tree, without the item itself and what is inside it
  const under = (parent, depth) => {
    for (const folder of folders.filter((f) => f.parent === parent && f.id !== item.id)
      .sort((a, b) => a.name.localeCompare(b.name, undefined, { numeric: true }))) {
      choice(folder.id, folder.name, depth);
      if (depth < 32) under(folder.id, depth + 1);
    }
  };
  choice('', 'My files', 0);
  under('', 1);
  const list = h('div.choices', { role: 'radiogroup', 'aria-label': 'Folder' }, choices);
  dialog(`Move “${item.name}”`, list, 'Move here', () => {
    const picked = list.querySelector('input:checked');
    return change(item, 'move', { parent: picked.value }, 'Moved.');
  });
}

/** The actions on one folder or document, under the button that was pressed. */
function itemMenu(button, item, { leave } = {}) {
  const failed = (error) => toast(error.message);
  const action = (iconName, label, run) => h('button', {
    type: 'button', role: 'menuitem', onclick: () => { menu.hidePopover(); run(); },
  }, icon(iconName), label);
  const actions = item.parent === 'trash'
    ? [action('restore', 'Restore', () => change(item, 'restore', {}, 'Restored.').catch(failed)),
      action('folder', 'Move to…', () => moveDialog(item))]
    : [action('rename', 'Rename', () => renameDialog(item)),
      action('folder', 'Move to…', () => moveDialog(item)),
      action('trash', 'Move to trash', () => change(item, 'trash', {}, 'Moved to trash.', leave).catch(failed))];
  const menu = h('div.menu', { popover: 'auto', role: 'menu' }, actions);
  menu.addEventListener('toggle', (event) => { if (event.newState === 'closed') menu.remove(); });
  document.body.append(menu);
  menu.showPopover();
  const at = button.getBoundingClientRect();
  menu.style.left = `${Math.max(8, at.right - menu.offsetWidth)}px`;
  menu.style.top = `${at.bottom + menu.offsetHeight > innerHeight ? at.top - menu.offsetHeight : at.bottom}px`;
  menu.querySelector('button').focus();
}

const moreButton = (item, options) => h('button.icon-button.more', {
  type: 'button', title: 'Actions', 'aria-label': `Actions for ${item.name}`, 'aria-haspopup': 'menu',
  onclick: (event) => itemMenu(event.currentTarget, item, options),
}, icon('more'));

/** Sends PDF and EPUB files one after another into a folder. */
async function importFiles(files, folder) {
  let done = 0;
  for (const file of files) {
    toast(`Importing ${file.name}…`);
    const type = /\.epub$/i.test(file.name) ? 'application/epub+zip' : 'application/pdf';
    try {
      const reply = await fetch('/site/api/import', {
        method: 'POST', body: file, headers: {
          'Content-Type': type, 'X-File-Name': encodeURIComponent(file.name.replace(/\.(pdf|epub)$/i, '')), 'X-Folder': folder,
        },
      });
      if (reply.status === 401) { state.signedIn = false; return render(); }
      if (!reply.ok) throw new Error(await reply.text());
      done++;
    } catch (error) {
      toast(`${file.name}: ${error.message}`);
    }
  }
  if (!done) return;
  toast(`Imported ${plural(done, 'file', 'files')}.`);
  await refresh();
}

function importButton(folder) {
  const input = h('input', {
    type: 'file', accept: '.pdf,.epub,application/pdf,application/epub+zip', multiple: true, hidden: true,
    onchange: () => importFiles([...input.files], folder),
  });
  return [input, h('button.button.tool', { type: 'button', title: 'Import', 'aria-label': 'Import', onclick: () => input.click() },
    icon('upload'), h('span', {}, 'Import'))];
}

function newFolderButton(parent) {
  const open = () => {
    const input = h('input', { maxlength: 200, required: true, 'aria-label': 'Name', autofocus: true });
    dialog('New folder', h('div.field', {}, input), 'Create', async () => {
      await api('folders', { name: input.value, parent });
      toast('Folder created.');
      await refresh();
    });
  };
  return h('button.button.tool', { type: 'button', title: 'New folder', 'aria-label': 'New folder', onclick: open },
    icon('newFolder'), h('span', {}, 'New folder'));
}

// ---- library ----

function kindIcon(item) {
  return icon(item.kind === 'folder' ? 'folder' : item.kind === 'pdf' ? 'pdf' : item.kind === 'epub' ? 'epub' : 'notebook');
}
const hrefOf = (item) => (item.kind === 'folder' ? `/folder/${item.id}` : `/document/${item.id}`);

function cover(item) {
  if (item.kind === 'folder') return h('div.cover.folder', {}, icon('folder'));
  if (!item.firstPage) return h('div.cover', {}, kindIcon(item));
  const src = `/site/api/documents/${item.id}/pages/${item.firstPage}.${item.thumbnail ? 'png' : 'svg'}`;
  return h('div.cover', {}, h('img', { src, alt: '', loading: 'lazy' }));
}

function cards(items) {
  return h('div.grid', {}, items.map((item) =>
    h('a.card', { href: hrefOf(item) }, cover(item), h('div.name', {}, item.name), h('div.meta', {}, count(item)))));
}

function table(items, { showPlace = false } = {}) {
  const sorted = [...items].sort((a, b) => {
    if (a.kind === 'folder' && b.kind !== 'folder') return -1;
    if (b.kind === 'folder' && a.kind !== 'folder') return 1;
    return state.sort === 'updated' ? b.modified - a.modified : a.name.localeCompare(b.name, undefined, { numeric: true });
  });
  const sortBy = (key) => () => { state.sort = key; render(); };
  const names = new Map((state.items ?? []).map((i) => [i.id, i.name]));
  return h('table.files', {},
    h('thead', {}, h('tr', {},
      h('th', {}, h('button', { onclick: sortBy('name') }, 'Name')),
      showPlace ? h('th.hide-small', {}, 'Folder') : null,
      h('th.hide-small', {}, 'Pages/Items'),
      h('th', {}, h('button', { onclick: sortBy('updated') }, 'Updated')),
      h('th'))),
    h('tbody', {}, sorted.map((item) => h('tr.row', { onclick: (event) => { if (!event.target.closest('a, button')) go(hrefOf(item)); } },
      h('td.name', {}, h('a', { href: hrefOf(item) }, kindIcon(item), h('span', {}, item.name)),
        item.favorite ? h('span.star', { title: 'Favorite' }, ' ★') : null),
      showPlace ? h('td.muted.hide-small', {}, item.parent === 'trash' ? 'Trash' : names.get(item.parent) ?? 'My files') : null,
      h('td.muted.hide-small', {}, count(item)),
      h('td.muted', {}, showDate(item.modified)),
      h('td.actions', {}, moreButton(item))))));
}

function crumbs(items, id) {
  const byId = new Map(items.map((i) => [i.id, i]));
  const chain = [];
  for (let item = byId.get(id); item && chain.length < 32; item = byId.get(item.parent)) chain.unshift(item);
  const parts = [h('a', { href: '/myfiles' }, 'My files')];
  chain.forEach((item, i) => {
    parts.push(icon('chevron'));
    parts.push(i === chain.length - 1 ? h('span.title', {}, item.name) : h('a', { href: `/folder/${item.id}` }, item.name));
  });
  return h('div.crumbs', {}, parts);
}

async function libraryView(path) {
  const items = await loadLibrary(path === '/' || path === '/myfiles');
  const live = items.filter((i) => i.parent !== 'trash' && !isInTrash(items, i));
  const sortButton = h('button.icon-button', {
    title: 'Sort', 'aria-label': 'Change the order',
    onclick: () => { state.sort = state.sort === 'name' ? 'updated' : 'name'; render(); },
  }, icon('sort'));

  if (path === '/') {
    const recent = live.filter((i) => i.kind !== 'folder')
      .sort((a, b) => Math.max(b.opened, b.modified) - Math.max(a.opened, a.modified)).slice(0, 12);
    return {
      title: 'Home', top: [h('span.title', {}, 'Home')],
      body: h('div.scroll', {}, h('h2.section-title', {}, 'Recents'),
        recent.length ? cards(recent) : h('p.empty', {}, 'Nothing here yet. Sync a device with this server to see your files.')),
    };
  }
  const query = new URLSearchParams(location.search).get('q');
  if (path === '/myfiles' && query) {
    const words = query.toLowerCase().split(/\s+/).filter(Boolean);
    const found = items.filter((i) => words.every((w) => i.name.toLowerCase().includes(w) || i.tags.some((t) => t.toLowerCase().includes(w))));
    return {
      title: 'Search', top: [h('span.title', {}, `Search: ${query}`)],
      body: h('div.scroll', {}, found.length ? table(found, { showPlace: true }) : h('p.empty', {}, 'No names match.')),
    };
  }
  if (path === '/favorites') {
    const favorites = live.filter((i) => i.favorite);
    return {
      title: 'Favorites', top: [h('span.title', {}, 'Favorites'), h('span.grow'), sortButton],
      body: h('div.scroll', {}, favorites.length ? table(favorites, { showPlace: true })
        : h('p.empty', {}, 'Star a file on your tablet or in the desktop app to see it here.')),
    };
  }
  if (path === '/trash') {
    const trash = items.filter((i) => i.parent === 'trash');
    return {
      title: 'Trash', top: [h('span.title', {}, 'Trash'), h('span.grow'), sortButton],
      body: h('div.scroll', {}, trash.length ? table(trash) : h('p.empty', {}, 'The trash is empty.')),
    };
  }
  const folderId = path.startsWith('/folder/') ? decodeURIComponent(path.slice(8)) : '';
  const folder = items.find((i) => i.id === folderId);
  if (folderId && !folder) throw new Error('This folder does not exist (any more).');
  const inside = items.filter((i) => i.parent === folderId);
  const trashed = folder && (folder.parent === 'trash' || isInTrash(items, folder));
  return {
    title: folder?.name ?? 'My files',
    top: [folderId ? crumbs(items, folderId) : h('span.title', {}, 'My files'), h('span.grow'), sortButton,
      ...(trashed ? [] : [newFolderButton(folderId), ...importButton(folderId)])],
    body: h('div.scroll', {}, inside.length ? table(inside) : h('p.empty', {}, 'This folder is empty.')),
  };
}

function isInTrash(items, item) {
  const byId = new Map(items.map((i) => [i.id, i]));
  for (let p = byId.get(item.parent), n = 0; p && n < 32; p = byId.get(p.parent), n++) if (p.parent === 'trash') return true;
  return false;
}

// ---- reading a document ----

let zoom = 1;

async function documentView(id) {
  const [doc] = await Promise.all([api(`documents/${encodeURIComponent(id)}`), loadLibrary()]);
  const item = state.items.find((i) => i.id === doc.id);
  const parentHref = doc.parent === 'trash' ? '/trash' : doc.parent ? `/folder/${doc.parent}` : '/myfiles';
  const total = doc.pageList.length;
  const pageNo = h('div.floating.pageno', { 'aria-live': 'polite' }, total ? `1 / ${total}` : '0 / 0');
  const pages = h('div.pages', {}, doc.pageList.map((page, i) =>
    h('div.page', { dataset: { index: i + 1 } },
      h('img', { src: `/site/api/documents/${doc.id}/pages/${page.id}.svg`, alt: `Page ${i + 1}`, loading: i < 3 ? 'eager' : 'lazy',
        width: 1404, height: 1872 }))));
  const applyZoom = () => {
    const width = Math.min(reader.clientWidth - 32, 880) * zoom;
    pages.style.width = `${Math.max(200, width)}px`;
    pages.style.margin = '0 auto';
  };
  const setZoom = (z) => { zoom = Math.min(4, Math.max(0.4, z)); applyZoom(); };
  const reader = h('div.reader', {},
    (doc.kind === 'pdf' || doc.kind === 'epub') && !doc.background
      ? h('p.notice', {}, `Pages show your writing only. Open the ${doc.kind.toUpperCase()} to read the pages it was written on.`) : null,
    total ? pages : h('p.empty', {}, 'This document has no pages.'));
  const controls = [pageNo,
      h('div.floating.zoom', {},
        h('button.icon-button', { title: 'Zoom out', 'aria-label': 'Zoom out', onclick: () => setZoom(zoom / 1.25) }, icon('minus')),
        h('button.icon-button', { title: 'Fit', 'aria-label': 'Fit to the window', onclick: () => setZoom(1) }, icon('reset')),
        h('button.icon-button', { title: 'Zoom in', 'aria-label': 'Zoom in', onclick: () => setZoom(zoom * 1.25) }, icon('plus')))];
  reader.addEventListener('scroll', () => {
    const top = reader.getBoundingClientRect().top + reader.clientHeight / 3;
    for (const el of pages.children) {
      const box = el.getBoundingClientRect();
      if (box.top <= top && box.bottom >= top) { pageNo.textContent = `${el.dataset.index} / ${total}`; break; }
    }
  }, { passive: true });
  const top = [
    h('div.doctab', {}, h('span', {}, doc.name),
      h('a.icon-button', { href: parentHref, title: 'Close', 'aria-label': 'Close the document' }, icon('close'))),
    h('span.grow'),
    doc.original ? h('a.button', { href: `/site/api/documents/${doc.id}/original`, target: '_blank', rel: 'noopener' },
      icon('open'), doc.kind === 'pdf' ? 'Open PDF' : 'Download EPUB') : null,
    item ? moreButton(item, { leave: parentHref }) : null,
  ];
  return { title: doc.name, top, body: h('div.reader-wrap', {}, reader, ...controls), mounted: () => { applyZoom(); window.onresize = () => reader.isConnected && applyZoom(); } };
}

// ---- devices and apps (pairing) ----

const isTablet = (d) => /tablet|remarkable|^rm/i.test(d.description) || !/desktop|mobile|android|ios|browser|web/i.test(d.description);
function deviceName(d) {
  const text = d.description.toLowerCase();
  if (text.includes('windows')) return 'Windows app';
  if (text.includes('mac')) return 'Mac app';
  if (text.includes('android')) return 'Android app';
  if (text.includes('ios')) return 'iOS app';
  if (isTablet(d)) return 'Paper tablet';
  return d.description || 'Device';
}

let countdown;

function otpPanel({ forTablet, back }) {
  clearInterval(countdown);
  const codeEl = h('div.code', {}, '········');
  const left = h('strong', {}, '');
  const again = h('button.link', { type: 'button', onclick: () => fetchCode() }, 'Get new code');
  const fetchCode = async () => {
    clearInterval(countdown);
    codeEl.textContent = '········';
    try {
      const { code, expiresIn } = await api('code', {});
      codeEl.textContent = code;
      const ends = Date.now() + expiresIn * 1000;
      const tick = () => {
        const s = Math.max(0, Math.round((ends - Date.now()) / 1000));
        left.textContent = `${Math.floor(s / 60)}min ${s % 60}s`;
        if (!s) { clearInterval(countdown); codeEl.textContent = 'expired'; }
      };
      tick();
      countdown = setInterval(() => { if (!document.body.contains(codeEl)) clearInterval(countdown); else tick(); }, 1000);
    } catch (error) {
      codeEl.textContent = '';
      toast(error.message);
    }
  };
  fetchCode();
  return h('section.panel', {}, h('div.otp', {},
    h('a.back', { href: back }, icon('back'), 'Back'),
    h('h3', {}, 'Verification code'),
    h('p', {}, forTablet ? 'Enter this one-time code on your paper tablet, and tap enter.'
      : 'Enter this one-time code in the desktop app to pair it with your server and sync your notes.'),
    h('p', {}, 'The code is valid for ', left),
    codeEl, again));
}

function approvePanel() {
  const code = new URLSearchParams(location.search).get('code') ?? '';
  const input = h('input', { name: 'code', value: code, placeholder: 'abcdefgh', 'aria-label': 'Code shown on the tablet', autocomplete: 'off',
    spellcheck: 'false', maxlength: 12, required: true });
  const button = h('button.button.primary', { type: 'submit' }, 'Approve');
  const form = h('form.approve', {
    onsubmit: async (event) => {
      event.preventDefault();
      button.disabled = true;
      try {
        await api('approve', { code: input.value });
        toast('Approved. The tablet finishes pairing within a few seconds.');
        input.value = '';
        history.replaceState(null, '', '/device/remarkable');
        await loadState();
        render();
      } catch (error) {
        toast(error.message);
      } finally {
        button.disabled = false;
      }
    },
  }, input, button);
  return h('section.panel', {},
    h('h2', {}, icon('tablet'), 'Approve a tablet'),
    h('div.row', {},
      h('div', {},
        h('p', {}, 'Is your tablet showing a code and waiting? Type that code here to let it in.'),
        h('p.hint', {}, state.waiting ? `${plural(state.waiting, 'device is', 'devices are')} waiting right now.` : 'No device is waiting right now.')),
      form),
    code ? h('p.warning', {}, 'This code came from a link. Approve it only if your own tablet shows the very same code right now.') : null);
}

function deviceTable(devices, title, limit) {
  const active = devices.filter((d) => !d.revoked);
  const rows = devices.sort((a, b) => Number(a.revoked) - Number(b.revoked) || b.paired.localeCompare(a.paired)).map((d) => {
    const action = h('td.action');
    const unpair = h('button.unpair', {
      type: 'button',
      onclick: () => {
        action.replaceChildren(h('span', {}, 'Unpair? '),
          h('button.unpair', { type: 'button', onclick: async () => {
            try { await api('revoke', { id: d.id }); toast(`${deviceName(d)} unpaired.`); await loadState(); render(); } catch (e) { toast(e.message); }
          } }, 'Yes'), ' · ',
          h('button.unpair', { type: 'button', onclick: () => action.replaceChildren(unpair) }, 'No'));
      },
    }, 'Unpair ›');
    action.append(d.revoked ? 'Unpaired' : unpair);
    return h('tr', { class: d.revoked ? 'revoked' : undefined },
      h('td.device', {}, icon(isTablet(d) ? 'tablet' : 'desktop'), deviceName(d)),
      h('td', {}, showDate(Date.parse(d.paired), longDate)),
      h('td.id.hide-small', {}, d.id),
      action);
  });
  return [
    h('div.divider', {}, h('span', {}, title), limit ? h('span.badge', {}, `✓ ${active.length} / ${limit}`) : null),
    rows.length ? h('table.devices', {},
      h('thead', {}, h('tr', {}, h('th', {}, title === 'Your devices' ? 'Paper tablet' : 'Application'), h('th', {}, 'Registered'),
        h('th.hide-small', {}, 'Device id'), h('th'))),
      h('tbody', {}, rows)) : h('p.empty', {}, 'Nothing is paired yet.'),
  ];
}

async function devicesView(path) {
  await loadState();
  if (!state.items) loadLibrary().then(() => {}).catch(() => {});
  const apps = /^\/device\/(apps|desktop|browser)/.test(path);
  const connect = path.endsWith('/connect');
  const tablets = state.devices.filter(isTablet);
  const others = state.devices.filter((d) => !isTablet(d));
  const pills = h('nav.pills', { 'aria-label': 'Devices and apps' },
    h('a', { href: '/device/remarkable', class: apps ? undefined : 'active' }, 'Tablet'),
    h('a', { href: '/device/apps', class: apps ? 'active' : undefined }, 'Apps'));
  let panels;
  if (apps) {
    panels = connect ? [otpPanel({ forTablet: false, back: '/device/apps' })] : [
      h('section.panel', {},
        h('h2', {}, icon('desktop'), 'Desktop app'),
        h('div.row', {},
          h('p', {}, 'Start reMarkablyLocal with ', h('code', {}, `--server ${location.host}`),
            ' once, then pair it with a one-time code to view, import and organize your files.'),
          h('a.button', { href: '/device/apps/connect' }, icon('plusPlain'), 'Pair app'))),
    ];
    panels.push(...deviceTable(others, 'Your apps'));
  } else {
    panels = connect ? [otpPanel({ forTablet: true, back: '/device/remarkable' })] : [
      h('section.panel', {},
        h('h2', {}, icon('tablet'), 'Paper tablet'),
        h('div.row', {},
          h('p', {}, 'Pair a tablet that asks for a one-time code. Once paired, its notes sync with this server and your apps.'),
          h('a.button', { href: '/device/remarkable/connect' }, icon('plusPlain'), 'Pair device'))),
      approvePanel(),
    ];
    panels.push(...deviceTable(tablets, 'Your devices', 5));
  }
  return {
    title: 'Devices and apps', account: true,
    top: [h('span.title', {}, 'My account')],
    body: h('div.scroll', {},
      h('h1', {}, 'Devices and apps'),
      h('p.lead', {}, 'Pair a new tablet or app with your own server, or unpair one you no longer use.'),
      pills, panels),
  };
}

// ---- start ----

(async () => {
  try {
    await loadState();
  } catch (error) {
    app.replaceChildren(h('p.empty', {}, `The server did not answer: ${error.message}`));
    return;
  }
  render();
})();
