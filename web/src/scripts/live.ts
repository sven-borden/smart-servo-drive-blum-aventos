// The parts marked data-live are the server's: every 10 s, and after each tap,
// they are replaced by its newest. Without this script every tap loads the page.
import { steps } from "../lib/steps.ts";

const trouble = document.getElementById("trouble");
let newest = 0;   // an answer that was overtaken by a later one is not shown
let sending = 0;
let pending: { timer: ReturnType<typeof setTimeout>; send: () => void } | undefined;   // minutes still being chosen

function put(page: Document): void {
  for (const part of document.querySelectorAll<HTMLElement>("[data-live]")) {
    const fresh = page.querySelector(`[data-live="${part.dataset["live"]}"]`);
    if (!fresh || fresh.innerHTML === part.innerHTML) continue;
    const focused = part.contains(document.activeElement) ? document.activeElement!.id : "";
    part.innerHTML = fresh.innerHTML;
    if (focused) document.getElementById(focused)?.focus({ preventScroll: true });
  }
}

async function show(url: string, init?: RequestInit): Promise<boolean> {
  const mine = ++newest;
  const response = await fetch(url, init).catch(() => undefined);
  if (!response?.ok) return false;
  const at = new URL(response.url);
  if (at.pathname !== location.pathname) {   // the passphrase is asked for again
    location.assign(at);
    return true;
  }
  const page = new DOMParser().parseFromString(await response.text(), "text/html");
  if (mine !== newest) return true;
  put(page);
  history.replaceState(null, "", at);
  return true;
}

async function send(form: HTMLFormElement, name: string, value: string): Promise<void> {
  const body = new URLSearchParams([...new FormData(form)].map(([k, v]) => [k, String(v)]));
  body.set(name, value);
  sending++;
  const saved = await show(location.pathname, { method: "POST", body, keepalive: true });
  sending--;
  if (trouble) trouble.hidden = saved;
  if (!saved) void refresh();   // back to what the server has
}

/** Quick taps count together: the number moves at once and is sent when the taps stop. */
function step(form: HTMLFormElement, value: number): void {
  const [less, more] = form.querySelectorAll<HTMLButtonElement>('button[name="minutes"]');
  const next = steps(value);
  form.querySelector("output")!.value = `${value} min`;
  less!.value = String(next.less);
  more!.value = String(next.more);
  less!.disabled = next.less === value;
  more!.disabled = next.more === value;
  clearTimeout(pending?.timer);
  const go = () => {
    clearTimeout(pending?.timer);
    pending = undefined;
    void send(form, "minutes", String(value));
  };
  pending = { timer: setTimeout(go, 700), send: go };
}

function refresh(): Promise<boolean> | undefined {
  return document.hidden || sending || pending ? undefined : show(location.href);
}

document.addEventListener("submit", (event) => {
  const form = event.target as HTMLFormElement;
  const button = event.submitter as HTMLButtonElement | null;
  if (!button || !form.closest("[data-live]")) return;
  event.preventDefault();
  if (button.name === "minutes") return step(form, Number(button.value));
  pending?.send();
  void send(form, button.name, button.value);
});
document.addEventListener("click", (event) => {
  const cabinet = (event.target as Element).closest<HTMLAnchorElement>("a.cab");
  if (!cabinet || event.metaKey || event.ctrlKey || event.shiftKey) return;
  event.preventDefault();
  pending?.send();
  void show(cabinet.href);
});
window.addEventListener("pagehide", () => pending?.send());
setInterval(refresh, 10_000);
document.addEventListener("visibilitychange", refresh);
