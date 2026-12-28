// Every 10 s, the parts marked data-live are replaced by the server's newest.
// The forms are not among them, so nothing being typed is lost.
async function refresh() {
  if (document.hidden) return;
  const response = await fetch(location.href).catch(() => undefined);
  if (!response?.ok || response.redirected) return;
  const page = new DOMParser().parseFromString(await response.text(), "text/html");
  for (const part of document.querySelectorAll<HTMLElement>("[data-live]")) {
    const fresh = page.querySelector(`[data-live="${part.dataset["live"]}"]`);
    if (fresh && fresh.innerHTML !== part.innerHTML) part.innerHTML = fresh.innerHTML;
  }
}
setInterval(refresh, 10_000);
document.addEventListener("visibilitychange", refresh);
