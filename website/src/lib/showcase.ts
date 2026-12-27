// The showcase's projects (src/data/showcase.json, the same fields as awesome-bui's projects/*.json), with
// each one's screenshot and the colour its card backdrop is tinted with, found from the screenshot itself.
import { join } from "node:path";
import type { ImageMetadata } from "astro";
import sharp from "sharp";
import projects from "../data/showcase.json";

export type Category = "Apps" | "Demos";

export interface Project {
  name: string;
  description: string;
  category: Category;
  tags: string[];
  author: string;
  /** Absent for a project whose repository isn't public: its card then has no link. */
  repo_url?: string;
  /** The file in src/assets/showcase, without its extension. */
  screenshot: string;
  alt: string;
}

export interface Entry extends Project {
  image: ImageMetadata;
  /** The screenshot's dominant colour, as a CSS colour. */
  tint: string;
  /** What the search box looks through. */
  haystack: string;
}

const images = import.meta.glob<{ default: ImageMetadata }>("../assets/showcase/*.webp", { eager: true });

async function tintOf(file: string): Promise<string> {
  const { dominant } = await sharp(join(process.cwd(), "src/assets/showcase", `${file}.webp`)).resize(48).stats();
  return `rgb(${dominant.r} ${dominant.g} ${dominant.b})`;
}

export async function loadShowcase(): Promise<Entry[]> {
  return Promise.all(
    (projects as Project[]).map(async (p) => {
      const image = images[`../assets/showcase/${p.screenshot}.webp`]?.default;
      if (!image) throw new Error(`showcase: no src/assets/showcase/${p.screenshot}.webp for "${p.name}"`);
      return { ...p, image, tint: await tintOf(p.screenshot), haystack: [p.name, p.description, p.author, p.category, ...p.tags].join(" ").toLowerCase() };
    }),
  );
}

export const categories = ["Apps", "Demos"] as const satisfies readonly Category[];
