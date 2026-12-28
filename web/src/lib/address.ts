// The site's own address, as browsers and the board write it. Two proxies stand
// before the server at borden.ch, and what reaches it is plain http; so the
// address is told, not guessed.

/** FLAPS_ADDRESS, such as https://flaps.borden.ch, or undefined if it is not set. */
export function address(): string | undefined {
  const value = process.env["FLAPS_ADDRESS"];
  return value && URL.canParse(value) ? new URL(value).origin : undefined;
}

/** For the pages: without FLAPS_ADDRESS, what the request says. */
export function addressFor(request: Request, url: URL): string {
  const protocol = request.headers.get("x-forwarded-proto") ?? url.protocol.replace(":", "");
  return address() ?? `${protocol}://${request.headers.get("host")}`;
}
