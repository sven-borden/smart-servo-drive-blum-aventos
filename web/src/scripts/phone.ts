// "Messages on this device": asks the browser for a push subscription and hands
// it to the server.
const panel = document.getElementById("phone")!;
const said = document.getElementById("said")!;
const key = panel.dataset["key"]!;

type State = "ios" | "none" | "error" | "denied" | "off" | "on";
function show(state: State): void {
  for (const part of panel.querySelectorAll<HTMLElement>("[data-when]")) part.hidden = part.dataset["when"] !== state;
}

const api = async (body: object): Promise<{ id?: number; sent?: boolean }> => {
  const response = await fetch("/api/push", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  if (!response.ok || response.redirected) throw new Error(`the site answered ${response.status}`);
  return response.json();
};

const worker = async () => (await navigator.serviceWorker.register("/sw.js"), navigator.serviceWorker.ready);
const current = async () => (await worker()).pushManager.getSubscription();

/** The list of devices as the server has it now, with this one marked. */
async function list(mine?: number): Promise<void> {
  const here = document.getElementById("phones");
  const response = await fetch("/settings").catch(() => undefined);
  if (here && response?.ok && !response.redirected) {
    const theirs = new DOMParser().parseFromString(await response.text(), "text/html").getElementById("phones");
    const open = here.querySelector("details")?.open;
    if (theirs) here.innerHTML = theirs.innerHTML;
    if (open) here.querySelector("details")?.setAttribute("open", "");
  }
  if (mine) mark(mine);
}
function mark(id: number): void {
  const since = document.querySelector(`#phones [data-phone="${id}"] .muted`);
  if (since && !since.textContent?.endsWith(", this one")) since.append(", this one");
}

/** On only if the server knows this browser too: it may have been removed from another one. */
async function look(): Promise<void> {
  if (!("serviceWorker" in navigator && "PushManager" in window && "Notification" in window)) {
    const apple = /iPhone|iPad/.test(navigator.userAgent) || (navigator.userAgent.includes("Macintosh") && navigator.maxTouchPoints > 1);
    return show(apple ? "ios" : "none");
  }
  if (Notification.permission === "denied") return show("denied");
  const subscription = await current();
  // A site that cannot be reached is not a browser that cannot receive messages.
  const found = subscription ? await api({ act: "find", endpoint: subscription.endpoint }).catch(() => undefined) : {};
  if (!found) return show("error");
  if (found.id) mark(found.id);
  show(found.id ? "on" : "off");
}

const actions: Record<string, () => Promise<string>> = {
  async on() {
    // First of all, in the tap itself: Safari asks only then.
    if ((await Notification.requestPermission()) !== "granted") {
      await look();
      return Notification.permission === "denied" ? "" : "Not turned on.";
    }
    const { pushManager } = await worker();
    await (await pushManager.getSubscription())?.unsubscribe();   // it may belong to another key
    const subscription = await pushManager.subscribe({ userVisibleOnly: true, applicationServerKey: key });
    const { id } = await api({ act: "on", subscription });
    show("on");
    await list(id);
    return "Turned on. Send a test to see one.";
  },
  async off() {
    const subscription = await current();
    if (subscription) {
      await api({ act: "off", endpoint: subscription.endpoint });
      await subscription.unsubscribe();
    }
    show("off");
    await list();
    return "Turned off on this device.";
  },
  async test() {
    const subscription = await current();
    const { sent } = subscription ? await api({ act: "test", endpoint: subscription.endpoint }) : {};
    if (!sent) await look();
    return sent ? "Sent. It shows in a few seconds." : "The test could not be sent.";
  },
};

panel.addEventListener("click", async (event) => {
  const button = (event.target as Element).closest<HTMLButtonElement>("button[data-do]");
  if (!button) return;
  button.disabled = true;
  said.textContent = "";
  said.textContent = await actions[button.dataset["do"]!]!().catch((error: Error) => `That did not work: ${error.message}.`);
  button.disabled = false;
});
look().catch(() => show("none"));
