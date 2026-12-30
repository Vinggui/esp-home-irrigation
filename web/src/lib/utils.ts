import { clsx, type ClassValue } from "clsx"
import { twMerge } from "tailwind-merge"

export function cn(...inputs: ClassValue[]) {
  return twMerge(clsx(inputs))
}

// Small volumes need a decimal, or 0.4 L would show as 0
export const formatLiters = (liters: number) => liters.toFixed(liters < 100 ? 1 : 0)
