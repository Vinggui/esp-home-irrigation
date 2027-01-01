// Stands in for the controller's WebSocket in the demo build. It follows the same
// rules as the firmware (src/zone, src/mqtt), but runs in the browser and keeps its
// state only until the page is reloaded.

const PINS = [32, 33, 27, 14]; // gates 1 to 4
const MAX_ZONES = PINS.length;
const MAX_SCHEDULES = 5;
const MAX_MINUTES = 240;
const MAX_NAME_LENGTH = 40;
const DAYS = ["sun", "mon", "tue", "wed", "thu", "fri", "sat"];
const SEASONS = ["winter", "spring", "summer", "fall"] as const;

type Schedule = { id: number; enabled: boolean; start_time: number; duration: number; days_of_week: string[] };
type DemoZone = {
  id: number;
  name: string;
  pin: number;
  flow: number;
  timer: number;
  endsAt: number; // ms, 0 while stopped
  sampledAt: number;
  volume: number;
  cost: number;
  days: number; // days of use, for the daily average
  schedules: Schedule[];
};

const schedule = (id: number, enabled: boolean, hour: number, minute: number, duration: number, days: string): Schedule =>
  ({ id, enabled, start_time: hour * 3600 + minute * 60, duration, days_of_week: days.split(" ") });

const newZone = (id: number, pin: number): DemoZone => ({
  id, pin, name: "New Zone", flow: 10, timer: 10, endsAt: 0, sampledAt: 0, volume: 0, cost: 0, days: 1, schedules: [],
});

export class DemoSocket {
  readyState: number = WebSocket.CONNECTING;
  onopen: (() => void) | null = null;
  onmessage: ((event: MessageEvent) => void) | null = null;
  onclose: (() => void) | null = null;

  private zones: DemoZone[] = [
    { ...newZone(0, 32), name: "Front lawn", flow: 12, timer: 15, volume: 2520, cost: 12.6, days: 14,
      schedules: [schedule(0, true, 6, 0, 20, "mon wed fri"), schedule(1, false, 19, 30, 10, "sun")] },
    { ...newZone(1, 33), name: "Vegetable beds", flow: 4.5, timer: 20, volume: 1134, cost: 5.67, days: 14,
      schedules: [schedule(0, true, 6, 30, 25, "tue thu sat")] },
    { ...newZone(2, 27), name: "Drip line", flow: 0.6, timer: 45, volume: 113.4, cost: 0.567, days: 14,
      schedules: [schedule(0, true, 20, 0, 45, "sun wed")] },
  ];
  private literCost = 0.005;
  private seasonal: any = {
    enabled: true, spring: { multiplier: 1 }, summer: { multiplier: 1.4 }, fall: { multiplier: 0.8 }, winter: { multiplier: 0.4 },
  };
  private mqtt = { enabled: false, host: "", port: 1883, username: "", has_password: false };
  private lastMinute = Math.floor(Date.now() / 60000);
  private ticker: ReturnType<typeof setInterval>;

  constructor() {
    this.ticker = setInterval(() => this.tick(), 1000);
    setTimeout(() => {
      if (this.readyState !== WebSocket.CONNECTING) return;
      this.readyState = WebSocket.OPEN;
      this.onopen?.();
      this.sendSnapshot();
      this.sendMqttStatus();
    }, 200);
  }

  close() {
    this.readyState = WebSocket.CLOSED;
    clearInterval(this.ticker);
  }

  send(text: string) {
    const request = JSON.parse(text);
    // Answer later, as a real connection does
    setTimeout(() => {
      if (request.api_handler === "set_mqtt_config") {
        const { enabled, host, port, username, password } = request;
        this.mqtt = {
          enabled, host, port, username,
          has_password: password === undefined ? this.mqtt.has_password : password !== "",
        };
        this.emit({ api_response: "set_mqtt_config", status: true });
        this.sendMqttStatus();
        return;
      }
      const status = this.handle(request);
      this.emit({ api_response: request.command, status });
      this.sendSnapshot();
    }, 80);
  }

  private emit(message: object) {
    if (this.readyState !== WebSocket.OPEN) return;
    this.onmessage?.(new MessageEvent("message", { data: JSON.stringify(message) }));
  }

  private handle(request: any): boolean {
    const zone = this.zones.find((candidate) => candidate.id === request.zone);
    switch (request.command) {
      case "create_new_zone": {
        const id = PINS.findIndex((_, index) => !this.zones.some((other) => other.id === index));
        if (id < 0 || this.zones.length >= MAX_ZONES) return false;
        const isFree = (pin: number) => !this.zones.some((other) => other.pin === pin);
        const pin = isFree(PINS[id]) ? PINS[id] : PINS.find(isFree)!;
        this.zones = [...this.zones, newZone(id, pin)].sort((a, b) => a.id - b.id);
        return true;
      }
      case "set_zone_state":
        if (!zone) return false;
        if (request.duration >= 1) zone.timer = Math.min(MAX_MINUTES, Math.floor(request.duration));
        this.run(zone, request.value ? zone.timer : 0);
        return true;
      case "update_zones":
        for (const update of request.zones) {
          const target = this.zones.find((candidate) => candidate.id === update.zone);
          if (target) this.run(target, update.value ? target.timer : 0);
        }
        return true;
      case "set_zone_name":
        if (!zone) return false;
        zone.name = String(request.name).slice(0, MAX_NAME_LENGTH);
        return true;
      case "set_zone_output": {
        const pin = PINS[request.gate - 1];
        if (!zone || !pin || this.zones.some((other) => other !== zone && other.pin === pin)) return false;
        zone.pin = pin;
        return true;
      }
      case "reset_zone_usage":
        if (!zone) return false;
        Object.assign(zone, { volume: 0, cost: 0, days: 1 });
        return true;
      case "set_water_cost":
        if (!(request.cost >= 0)) return false;
        this.literCost = request.cost;
        return true;
      case "set_seasonal_settings":
        this.seasonal = request.settings;
        return true;
      case "save_schedules":
        this.zones = this.zones.filter((other) => !request.deleted_zones?.includes(other.id));
        for (const saved of request.zones) {
          const target = this.zones.find((candidate) => candidate.id === saved.id);
          if (!target) continue;
          target.name = String(saved.name).slice(0, MAX_NAME_LENGTH);
          if (saved.flowRate > 0) target.flow = saved.flowRate;
          target.schedules = saved.schedules.slice(0, MAX_SCHEDULES).map((entry: any, id: number) => {
            const [hours, minutes] = entry.startTime.split(":").map(Number);
            return {
              id, enabled: entry.enabled, start_time: hours * 3600 + minutes * 60,
              duration: entry.duration, days_of_week: entry.days,
            };
          });
        }
        return true;
      default:
        return false;
    }
  }

  private run(zone: DemoZone, minutes: number) {
    this.addUsage(zone);
    zone.sampledAt = Date.now();
    zone.endsAt = minutes > 0 ? Date.now() + minutes * 60000 : 0;
  }

  private addUsage(zone: DemoZone) {
    if (!zone.endsAt) return;
    const now = Math.min(Date.now(), zone.endsAt);
    const liters = (zone.flow * Math.max(0, now - zone.sampledAt)) / 60000;
    zone.volume += liters;
    zone.cost += liters * this.literCost;
    zone.sampledAt = now;
    if (now >= zone.endsAt) zone.endsAt = 0;
  }

  private tick() {
    const running = this.zones.some((zone) => zone.endsAt);
    this.zones.forEach((zone) => this.addUsage(zone));
    const started = this.startScheduledRuns();
    if (running || started) this.sendSnapshot();
  }

  private startScheduledRuns(): boolean {
    const minute = Math.floor(Date.now() / 60000);
    if (minute === this.lastMinute) return false;
    this.lastMinute = minute;

    const now = new Date();
    const season = SEASONS[Math.floor(((now.getMonth() + 1) % 12) / 3)];
    const factor = this.seasonal.enabled ? this.seasonal[season].multiplier : 1;
    const startsNow = now.getHours() * 3600 + now.getMinutes() * 60;
    let started = false;
    for (const zone of this.zones) {
      const base = Math.max(0, ...zone.schedules
        .filter((entry) => entry.enabled && entry.start_time === startsNow && entry.days_of_week.includes(DAYS[now.getDay()]))
        .map((entry) => entry.duration));
      const minutes = Math.round(base * factor);
      if (minutes > 0 && zone.endsAt < Date.now() + minutes * 60000) {
        this.run(zone, minutes);
        started = true;
      }
    }
    return started;
  }

  private sendMqttStatus() {
    // There is no broker behind the demo, so it never claims to be connected
    this.emit({ api_data: "mqtt_status", ...this.mqtt, connected: false, base_topic: "irrigation/demo" });
  }

  private sendSnapshot() {
    this.emit({
      api_data: "all_zones_update",
      water_cost_per_liter: this.literCost,
      seasonal_settings: this.seasonal,
      gate_outputs: PINS.map((pin, index) => ({ gate: index + 1, pin })),
      zones: this.zones.map((zone) => ({
        zone_id: zone.id,
        zone_name: zone.name,
        pin_number: zone.pin,
        is_active: zone.endsAt > 0,
        flow_rate: zone.flow,
        manual_timer: zone.timer,
        active_until: zone.endsAt ? Math.ceil((zone.endsAt - Date.now()) / 1000) : 0,
        stats: { totalVolume: zone.volume, totalCost: zone.cost, averageDaily: zone.volume / zone.days },
        schedules: zone.schedules,
      })),
    });
  }
}
