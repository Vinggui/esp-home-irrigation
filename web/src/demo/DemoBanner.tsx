import React from "react";

export default function DemoBanner() {
  return (
    <p className="mb-4 flex flex-wrap items-center justify-center gap-x-4 gap-y-1 rounded-md bg-blue-900 px-4 py-2 text-center text-sm text-white">
      <span>Demo with a simulated controller. Nothing is watered, and a reload starts over.</span>
      <a href="../index.html" className="underline">About this project</a>
    </p>
  );
}
