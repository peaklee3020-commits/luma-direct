"use strict";
const $ = (s, scope = document) => scope.querySelector(s);
const $$ = (s, scope = document) => Array.from(scope.querySelectorAll(s));

document.documentElement.classList.add("interactive");
const menu = $(".hamburger");
function setMenu(open) {
  menu.setAttribute("aria-expanded", String(open));
  $("#nav").classList.toggle("open", open);
}
menu.addEventListener("click", () => setMenu(menu.getAttribute("aria-expanded") !== "true"));
document.addEventListener("click", e => {
  if (!e.target.closest(".hamburger")) setMenu(false);
});
$$(".side-mobile a").forEach(link => link.addEventListener("click", () => {
  $(".side-mobile").open = false;
}));

// A single pressed button in each group. Arrows move without tabbing through the page.
for (const group of $$("[data-switch]")) {
  const items = $$("button", group);
  items.forEach((btn, i) => {
    btn.addEventListener("click", () => {
      for (const item of items) {
        item.setAttribute("aria-pressed", String(item === btn));
        const id = item.getAttribute("aria-controls");
        if (id) document.getElementById(id).hidden = item !== btn;
      }
      if (btn.dataset.img) {
        const windowLink = $("#preview");
        const photo = $("img", windowLink);
        const title = btn.textContent.trim();
        windowLink.href = photo.src = "media/v416/mac-" + btn.dataset.img + ".png";
        windowLink.setAttribute("aria-label", "打开" + title + "原图");
        photo.alt = title + " · Luma Direct 0.4.16 界面示例，演示数据";
      }
    });
    btn.addEventListener("keydown", e => {
      if (!["ArrowRight", "ArrowLeft"].includes(e.key)) return;
      e.preventDefault();
      const next = items[(i + items.length + (e.key === "ArrowRight" ? 1 : -1)) % items.length];
      next.focus();
      next.click();
    });
  });
}

const search = $("#finder");
const input = $("input", search);
const hits = $("#hits");
let records, loading = false;
if (!/Mac|iPad|iPhone/.test(navigator.platform)) $(".find kbd").textContent = "Ctrl K";

function statusMessage(message) {
  const p = document.createElement("p");
  p.textContent = message;
  hits.replaceChildren(p);
}
function results() {
  if (!records) return;
  const terms = input.value.trim().toLowerCase().split(/\s+/).filter(Boolean);
  const sorted = [];
  for (const [topic, title, href, body] of records) {
    const heading = (topic + " " + title).toLowerCase();
    const text = body.toLowerCase();
    if (!terms.length) {
      if (["quickstart.html", "guide.html", "troubleshooting.html", "install.html", "roadmap.html"].includes(href))
        sorted.push({topic, title, href, score: 0});
      continue;
    }
    if (!terms.every(t => heading.includes(t) || text.includes(t))) continue;
    const score = terms.reduce((n, word) => n + (title.toLowerCase().includes(word) ? 5 : heading.includes(word) ? 2 : 1), 0);
    const offset = Math.max(0, text.indexOf(terms[0]) - 25);
    sorted.push({topic, title, href, score, snippet: (offset ? "…" : "") + body.slice(offset, offset+95)});
  }
  hits.replaceChildren();
  if (!sorted.length) return statusMessage("没有匹配的结果。试试更短的关键词。");
  for (const entry of sorted.sort((a, b) => b.score - a.score).slice(0, 14)) {
    const el = document.createElement("a");
    el.href = entry.href;
    for (const [tag, value] of [["small", entry.topic], ["b", entry.title], ["span", entry.snippet]]) {
      if (!value) continue;
      const part = document.createElement(tag);
      part.textContent = value;
      el.append(part);
    }
    el.onclick = () => search.close();
    hits.append(el);
  }
  hits.scrollTop = 0;
}

async function openSearch() {
  setMenu(false);
  if (!search.open) search.showModal();
  input.select();
  if (records) return results();
  if (loading) return;
  loading = true;
  statusMessage("正在读取文档索引…");
  try {
    const response = await fetch("search.json", {credentials: "omit"});
    if (!response.ok) throw Error("Unavailable index");
    records = await response.json();
    results();
  } catch {
    statusMessage("文档索引暂时无法读取，请稍后重试，或打开文档中心。");
  } finally {
    loading = false;
  }
}
$(".find").addEventListener("click", openSearch);
search.addEventListener("click", event => {
  if (event.target === search) search.close();
});
input.addEventListener("input", results);
document.addEventListener("keydown", e => {
  if (e.isComposing) return;
  if (e.key === "Escape") setMenu(false);
  if ((e.key === "/" && !search.open && !e.metaKey && !e.ctrlKey && !e.altKey) ||
      (e.key.toLowerCase() === "k" && (e.metaKey || e.ctrlKey))) {
    e.preventDefault();
    openSearch();
  }
  if (!search.open) return;
  if (e.key === "Enter" && e.target === input) {
    e.preventDefault();
    $("a", hits)?.click();
  } else if (["ArrowDown", "ArrowUp"].includes(e.key)) {
    const options = [input, ...$$("a", hits)];
    const i = options.indexOf(document.activeElement);
    if (i < 0) return;
    e.preventDefault();
    options[(i + (e.key === "ArrowDown" ? 1 : -1) + options.length) % options.length].focus();
  }
});

if (navigator.clipboard && window.isSecureContext) {
  for (const pre of $$(".prose pre:not(.legal)")) {
    const copy = document.createElement("button");
    copy.className = "copy";
    copy.textContent = "复制";
    copy.setAttribute("aria-label", "复制代码");
    copy.addEventListener("click", async () => {
      try {
        await navigator.clipboard.writeText($("code", pre).textContent);
        copy.textContent = "已复制";
      } catch {
        copy.textContent = "请手动复制";
      }
      setTimeout(() => {copy.textContent = "复制";}, 1800);
    });
    const wrap = document.createElement("div");
    wrap.className = "snippet";
    pre.before(wrap);
    wrap.append(pre, copy);
  }
}
const sections = $$(".prose h2");
if (sections.length) {
  const targets = $$(".outline a");
  function updateOutline() {
    let current = 0;
    sections.forEach((section, i) => {if (section.getBoundingClientRect().top <= 124) current = i;});
    targets.forEach((link,i) => link.classList.toggle("active", i === current));
  }
  document.addEventListener("scroll", updateOutline, {passive:true});
  updateOutline();
}
