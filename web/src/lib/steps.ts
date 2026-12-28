/** The minutes one step down and one step up, as the home page's two buttons set them. 7.5 goes to 7 or 8. */
export const steps = (minutes: number) => ({ less: Math.max(1, Math.ceil(minutes) - 1), more: Math.min(60, Math.floor(minutes) + 1) });
