// The parts marked data-live are the server's. They are replaced by its newest
// after each tap, every 2 s while something moves or somebody has just looked,
// and every 10 s otherwise. Without this script every tap loads the page.
import { steps } from "../lib/steps.ts";

const FAST = 2_000;
const SLOW = 10_000;
const AGAIN = 5_000;       // while the site cannot be reached
const AWAKE = 120_000;     // after a look or a tap the page asks fast for this long
const CHOICE = 60_000;     // a tapped cabinet stays in the panel for this long after the last tap
const READABLE = 8_000;    // "not saved" stays at least this long
const CALM_PX = 120;       // further down, a list that is being read is not moved
const TAPPED = "flaps-tapped";

type Answer = "ok" | "none" | "bad";   // the site answered, could not be reached, or answered with an error
interface Choosing {
  timer: ReturnType<typeof setTimeout>;
  send: () => void;
  undo: () => void;   // back to the minutes before the first tap
  was: string;
}

const trouble = document.getElementById("trouble");
const stale = document.getElementById("stale");
const fresh = document.getElementById("fresh");
const TIME = new Intl.DateTimeFormat("de-CH", { timeZone: "Europe/Zurich", hour: "2-digit", minute: "2-digit" });

let newest = 0;   // an answer that was overtaken by a later one is not shown
let sending = 0;
let pending: Choosing | undefined;   // minutes still being chosen
let next: ReturnType<typeof setTimeout> | undefined;
let awake = performance.now();
let failures = 0;
let heardAt = new Date();           // the page shows what the site said then
let shownAt = performance.now();    // the same moment, for the seconds counted here
let troubleAt = 0;
let held: Document | undefined;     // news for a list that is being read
// A page without such a part does not change, as a day of the history that is over: it asks for nothing.
const alive = document.querySelector("[data-live]") !== null;

// ---------- the cabinet that was tapped ----------

// The address remembers the cabinet, so that a reload shows the same one. That
// must not last: the panel is there for the flap that matters now. A page that
// comes back hours later, as an installed app does, has no tap to go by.
function stored(): number {
  try {
    return Number(sessionStorage.getItem(TAPPED)) || 0;
  } catch {
    return 0;
  }
}
const arrived = (performance.getEntriesByType("navigation")[0] as PerformanceNavigationTiming | undefined)?.type;
let tapped = stored() || (arrived === "navigate" ? Date.now() : 0);

function tap(): void {
  awake = performance.now();
  tapped = Date.now();
  try {
    sessionStorage.setItem(TAPPED, String(tapped));
  } catch {
    // Without the store the choice ends with the page.
  }
}
/** The address to ask for news: without the tapped cabinet once nobody has tapped for a minute. */
function address(): string {
  const at = new URL(location.href);
  if (Date.now() - tapped >= CHOICE) at.searchParams.delete("flap");
  return at.href;
}

// ---------- what the server says ----------

function put(page: Document, also = false): void {
  for (const part of document.querySelectorAll<HTMLElement>("[data-live]")) {
    const theirs = page.querySelector(`[data-live="${part.dataset["live"]}"]`);
    if (!theirs || theirs.innerHTML === part.innerHTML) continue;
    // A list that is being read stays as it is, and so does one that would turn into another day's: "New lines" shows either.
    const key = (theirs as HTMLElement).dataset["key"];
    if (fresh && !also && part.dataset["calm"] !== undefined && (scrollY > CALM_PX || part.dataset["key"] !== key)) {
      held = page;
      fresh.hidden = false;
      continue;
    }
    const focused = part.contains(document.activeElement) ? document.activeElement!.id : "";
    part.innerHTML = theirs.innerHTML;
    if (key !== undefined) part.dataset["key"] = key;
    if (focused) document.getElementById(focused)?.focus({ preventScroll: true });
    if (fresh && part.dataset["calm"] !== undefined) {
      held = undefined;
      fresh.hidden = true;
    }
  }
  shownAt = performance.now();
}

async function show(url: string, init?: RequestInit): Promise<Answer> {
  const mine = ++newest;
  try {
    const response = await fetch(url, init);
    if (!response.ok) return "bad";
    const at = new URL(response.url);
    if (at.pathname !== location.pathname) {   // the passphrase is asked for again
      location.assign(at);
      return "ok";
    }
    const page = new DOMParser().parseFromString(await response.text(), "text/html");
    if (mine !== newest) return "ok";
    put(page);
    history.replaceState(null, "", at);
    return "ok";
  } catch {
    return "none";
  }
}

/** Every answer passes here, and every lack of one: the page says when its news is old. */
function heard(answer: Answer): void {
  if (answer === "ok") {
    failures = 0;
    heardAt = new Date();
    if (stale) stale.hidden = true;
    if (trouble && !trouble.hidden && performance.now() - troubleAt > READABLE) trouble.hidden = true;
    return;
  }
  failures++;
  // One lost answer is not worth a word. Two are, and so is a device that knows that it is offline.
  if (!stale || !stale.hidden || (failures < 2 && navigator.onLine)) return;
  stale.querySelector(".bc-alert__title")!.textContent = answer === "bad" ? "The site has trouble" : "No connection to the site";
  stale.querySelector(".bc-alert__text")!.textContent = `This is how it was at ${TIME.format(heardAt)}. The page tries again by itself.`;
  stale.hidden = false;
}

function wait(): number {
  if (failures) return failures === 1 ? FAST : AGAIN;
  return document.querySelector("[data-lively]") || performance.now() - awake < AWAKE ? FAST : SLOW;
}

async function refresh(): Promise<void> {
  if (!alive) return;
  clearTimeout(next);
  try {
    if (!document.hidden && !sending && !pending) heard(await show(address()));
  } finally {
    clearTimeout(next);
    if (!document.hidden) next = setTimeout(refresh, wait());
  }
}

// ---------- taps ----------

const WHY: Record<Exclude<Answer, "ok">, string> = {
  none: "Check the connection and try again.",
  bad: "The site has trouble: try again in a moment.",
};
/** Said right below the part that was tapped, and not at the end of the page. */
function notSaved(place: Element, what: string, answer: Exclude<Answer, "ok">): void {
  if (!trouble) return;
  trouble.textContent = `${what} ${WHY[answer]}`;
  place.after(trouble);
  trouble.hidden = false;
  trouble.scrollIntoView({ block: "nearest" });   // on a phone the end of the panel is the end of the screen
  troubleAt = performance.now();
}

async function send(form: HTMLFormElement, name: string, value: string, chosen?: Choosing): Promise<void> {
  const body = new URLSearchParams([...new FormData(form)].map(([k, v]) => [k, String(v)]));
  body.set(name, value);
  const place = form.closest("[data-live]")!;
  const on = form.querySelector('[role="switch"]')?.getAttribute("aria-checked") === "true";
  let answer: Answer = "none";
  sending++;
  try {
    answer = await show(location.pathname, { method: "POST", body, keepalive: true });
  } finally {
    sending--;
  }
  heard(answer);
  if (answer === "ok") {
    if (trouble) trouble.hidden = true;
    return;
  }
  chosen?.undo();
  notSaved(place, name === "minutes" && chosen ? `Not saved: still ${chosen.was}.` : name === "auto" ? `Not saved: “Closes by itself” is still ${on ? "on" : "off"}.` : "Not saved.", answer);
  void refresh();   // back to what the server has, once it can be reached
}

/** Quick taps count together: the number moves at once and is sent when the taps stop. */
function step(form: HTMLFormElement, value: number): void {
  const [less, more] = form.querySelectorAll<HTMLButtonElement>('button[name="minutes"]');
  const output = form.querySelector("output")!;
  /** The number and the two buttons for it. At its end a button is only marked as off, so that it keeps the focus. */
  const set = (minutes: number) => {
    const to = steps(minutes);
    output.value = `${minutes} min`;
    less!.value = String(to.less);
    more!.value = String(to.more);
    less!.setAttribute("aria-disabled", String(to.less === minutes));
    more!.setAttribute("aria-disabled", String(to.more === minutes));
  };
  const before = parseFloat(output.value);
  const first = pending ?? { was: output.value, undo: () => set(before) };
  set(value);
  clearTimeout(pending?.timer);
  const go = () => {
    const chosen = pending;
    clearTimeout(chosen?.timer);
    pending = undefined;
    void send(form, "minutes", String(value), chosen);
  };
  pending = { was: first.was, undo: first.undo, timer: setTimeout(go, 700), send: go };
}

/** A tapped cabinet counts like a button: no other question starts while its answer is on the way. */
async function look(url: string): Promise<void> {
  sending++;
  try {
    heard(await show(url));
  } finally {
    sending--;
  }
}

document.addEventListener("submit", (event) => {
  const form = event.target as HTMLFormElement;
  const button = event.submitter as HTMLButtonElement | null;
  if (!button || !form.closest("[data-live]")) return;
  event.preventDefault();
  tap();
  if (trouble) trouble.hidden = true;
  if (button.getAttribute("aria-disabled") === "true") return;   // the end of the minutes
  if (button.name === "minutes") return step(form, Number(button.value));
  pending?.send();
  void send(form, button.name, button.value);
});
document.addEventListener("click", (event) => {
  const cabinet = (event.target as Element).closest<HTMLAnchorElement>("a.cab");
  if (!cabinet || event.metaKey || event.ctrlKey || event.shiftKey) return;
  event.preventDefault();
  tap();
  pending?.send();
  void look(cabinet.href);
});

// ---------- a list that is being read ----------

function showHeld(): void {
  if (!held) return;
  const page = held;
  held = undefined;
  put(page, true);
}
fresh?.addEventListener("click", (event) => {
  event.preventDefault();
  showHeld();
  scrollTo({ top: 0 });
});
document.addEventListener("scroll", () => held && scrollY <= CALM_PX && put(held), { passive: true });

// A day picked from the calendar is shown at once. One that is typed waits for
// Enter or for the next field: every key would load a page otherwise.
let typed = false;
const day = (target: EventTarget | null) => (target instanceof HTMLInputElement && target.type === "date" && target.form && target.dataset["go"] !== undefined ? target : undefined);
document.addEventListener("keydown", (event) => {
  if (day(event.target) && event.key !== "Tab" && event.key !== "Enter") typed = true;
});
document.addEventListener("change", (event) => {
  const field = day(event.target);
  if (field?.value && !typed) field.form!.requestSubmit();
});
document.addEventListener("focusout", (event) => {
  const field = day(event.target);
  if (field?.value && typed && field.value !== field.defaultValue) field.form!.requestSubmit();
  typed = false;
});

// ---------- time ----------

/** The last minute is counted here, from the seconds that the site gave, never from this device's clock. At its end the site is asked. */
function tick(): void {
  if (document.hidden || (stale && !stale.hidden)) return;
  const passed = Math.floor((performance.now() - shownAt) / 1000);
  let over = false;
  for (const seconds of document.querySelectorAll<HTMLElement>("[data-left]")) {
    const left = Number(seconds.dataset["left"]) - passed;
    seconds.textContent = String(Math.max(1, left));
    over ||= left <= 0;
  }
  for (const bar of document.querySelectorAll<HTMLProgressElement>("progress[data-value]")) bar.value = Number(bar.dataset["value"]) + passed;
  if (over) void refresh();
}

function back(): void {
  if (document.hidden) return;
  awake = performance.now();
  void refresh();
}
document.addEventListener("visibilitychange", back);
window.addEventListener("pageshow", (event) => event.persisted && back());
window.addEventListener("online", () => void refresh());
window.addEventListener("offline", () => heard("none"));
window.addEventListener("pagehide", () => pending?.send());
setInterval(tick, 1000);
if (new URLSearchParams(location.search).has("flap") && Date.now() - tapped >= CHOICE) void refresh();
else next = setTimeout(refresh, wait());
