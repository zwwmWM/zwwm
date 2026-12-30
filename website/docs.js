'use strict';

{
  const $ = id => document.getElementById(id);
  const escape = text => text.replace(/[&<>"']/g, c => `&#${c.charCodeAt(0)};`);
  document.documentElement.classList.add('js');

  $('menu').addEventListener('click', () => {
    const open = $('pages').classList.toggle('open');
    $('menu').setAttribute('aria-expanded', open);
  });

  const index = SEARCH.map(([slug, page, id, heading, text]) => ({
    slug, page, id, heading, text,
    title: `${page} ${heading}`.toLowerCase(),
    body: text.toLowerCase(),
  }));

  function rank(item, words) {
    let score = 0;
    for (const word of words) {
      const inTitle = item.title.includes(word), inBody = item.body.includes(word);
      if (!inTitle && !inBody) return 0;
      score += (inTitle ? 10 : 0) + Math.min(item.body.split(word).length - 1, 5);
      if (item.body.startsWith(word)) score += 2;
    }
    return item.slug === 'changelog' ? score / 20 : score;
  }

  function excerpt(item, words) {
    const at = Math.max(0, Math.min(...words.map(w => item.body.indexOf(w)).filter(n => n >= 0), item.text.length) - 50);
    const part = item.text.slice(at === item.text.length - 50 ? 0 : at).slice(0, 170);
    const marks = new RegExp(`(${words.map(w => w.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('|')})`, 'gi');
    return part.split(marks).map((s, i) => i % 2 ? `<mark>${escape(s)}</mark>` : escape(s)).join('');
  }

  function search() {
    const words = $('search').value.toLowerCase().split(/\s+/).filter(Boolean);
    const active = words.join('').length > 1;
    $('results').hidden = !active;
    $('article').hidden = active;
    if (!active) return;
    const found = index.map(item => [rank(item, words), item]).filter(([score]) => score)
      .sort((a, b) => b[0] - a[0]).slice(0, 30).map(([, item]) => item);
    $('results').innerHTML = `<h2>${found.length ? 'Search results' : 'Nothing found'}</h2>` +
      (found.length ? '' : '<p>Try a setting name such as <code>inner-gap</code>, or a shorter word.</p>') +
      found.map(item => `<a href="${item.slug}.html${item.id ? `#${item.id}` : ''}"><strong>${escape(item.page)}${item.heading ? `: ${escape(item.heading)}` : ''}</strong><span>${excerpt(item, words)}</span></a>`).join('');
  }

  $('search').addEventListener('input', search);
  $('results').addEventListener('click', e => {
    if (!e.target.closest('a')) return;
    $('search').value = '';
    search();
  });
  document.addEventListener('keydown', e => {
    if (e.key === '/' && !/INPUT|TEXTAREA/.test(document.activeElement.tagName)) { e.preventDefault(); $('search').focus(); }
    if (e.key === 'Escape' && document.activeElement === $('search')) { $('search').value = ''; search(); }
  });
  search();

  for (const pre of document.querySelectorAll('.code pre')) {
    const button = document.createElement('button');
    button.className = 'copy';
    button.textContent = 'Copy';
    button.addEventListener('click', async () => {
      try {
        await navigator.clipboard.writeText(pre.textContent);
        button.textContent = 'Copied';
      } catch {
        getSelection().selectAllChildren(pre);
        button.textContent = 'Selected';
      }
      setTimeout(() => { button.textContent = 'Copy'; }, 1500);
    });
    pre.parentElement.append(button);
  }
}
