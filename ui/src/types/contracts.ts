// Mirrors schemas/deck.v1.schema.json & schemas/ipc.v1.schema.json 1:1.

export type DeckTheme = "studio-dark" | "paper-crisp";
export type DeckLanguage = "en" | "it" | "mixed";
export type SlideLayout = "single" | "split-2" | "grid";
export type ElementType = "code" | "chart" | "people" | "diagram_hotspot" | "pdf_hotspot";
export type ChartKind = "bar" | "line_scaling";
export type SeriesTone = "accent" | "ok" | "warn" | "muted";
export type ConfirmMode = "auto" | "soft_confirm";
export type TransitionAction =
  | "spotlight"
  | "zoom"
  | "isolate_series"
  | "trace_segment"
  | "callout_delta"
  | "flow_path"
  | "callout"
  | "next_slide"
  | "reset";

export interface NormalizedRegion {
  readonly x: number;
  readonly y: number;
  readonly w: number;
  readonly h: number;
}

export interface ChartSeriesColumn {
  readonly id: string;
  readonly label: string;
  readonly tone?: SeriesTone;
}

export interface TargetTransition {
  readonly action: TransitionAction;
  readonly lines?: readonly [number, number];
  readonly series?: string;
  readonly x_range?: readonly [string, string];
  readonly callout_x?: string;
  readonly linked_targets?: readonly string[];
  readonly waypoints?: readonly (readonly [number, number])[];
  readonly zoom?: number;
  readonly dim_others?: number;
  readonly duration_ms?: number;
  readonly region?: NormalizedRegion;
}

export interface SlideTarget {
  readonly id: string;
  readonly label: string;
  readonly triggers: readonly string[];
  readonly paraphrases?: readonly string[];
  readonly negative_triggers?: readonly string[];
  readonly confirm_mode?: ConfirmMode;
  readonly transition: TargetTransition;
}

export interface SlideElement {
  readonly id: string;
  readonly type: ElementType;
  readonly lang?: string;
  readonly source?: string;
  readonly asset_path?: string;
  readonly auto_ast?: boolean;
  readonly chart_kind?: ChartKind;
  readonly x_column?: string;
  readonly x_label?: string;
  readonly y_label?: string;
  readonly ideal_column?: string;
  readonly series_columns?: readonly ChartSeriesColumn[];
  readonly targets: readonly SlideTarget[];
}

export interface SlideSpec {
  readonly id: string;
  readonly title: string;
  readonly layout: SlideLayout;
  readonly hotwords?: readonly string[];
  readonly elements: readonly SlideElement[];
}

export interface DeckSpec {
  readonly schema_version: "1.0";
  readonly id: string;
  readonly title: string;
  readonly theme: DeckTheme;
  readonly language: DeckLanguage;
  readonly slides: readonly SlideSpec[];
}

export type ServerEventType =
  | "engine_status"
  | "transcript_partial"
  | "focus_target"
  | "reset_focus"
  | "preflight_report";

export interface ServerEvent {
  readonly v: 1;
  readonly type: ServerEventType;
  readonly ts_ms: number;
  readonly latency_ms?: number;
  readonly frozen?: boolean;
  readonly target_id?: string;
  readonly confidence?: number;
  readonly source?: "lexical" | "semantic" | "manual";
  readonly text?: string;
  readonly readiness_score?: number;
}

export type ClientCommandType =
  | "load_slide"
  | "set_freeze"
  | "manual_focus"
  | "manual_reset"
  | "run_preflight";

export interface ClientCommand {
  readonly v: 1;
  readonly type: ClientCommandType;
  readonly slide_id?: string;
  readonly frozen?: boolean;
  readonly target_id?: string;
}

// Watchdog-backed loopback IPC client: degrades gracefully to manual keyboard control if offline.
export class CueframeIpcClient {
  private ws: WebSocket | null = null;
  private readonly hostUrl: string;
  private readonly sessionToken: string;
  private readonly onEvent: (ev: ServerEvent) => void;

  public constructor(
    port: number,
    sessionToken: string,
    onEvent: (ev: ServerEvent) => void
  ) {
    this.hostUrl = `ws://127.0.0.1:${port}`;
    this.sessionToken = sessionToken;
    this.onEvent = onEvent;
  }

  public connect(): void {
    const socket = new WebSocket(this.hostUrl);
    this.ws = socket;

    socket.addEventListener("open", () => {
      socket.send(
        JSON.stringify({
          v: 1,
          type: "auth",
          token: this.sessionToken,
        })
      );
    });

    socket.addEventListener("message", (msg) => {
      if (typeof msg.data !== "string") {
        return;
      }
      const parsed = JSON.parse(msg.data) as ServerEvent;
      if (parsed.v === 1) {
        this.onEvent(parsed);
      }
    });
  }

  public send(cmd: ClientCommand): void {
    if (this.ws !== null && this.ws.readyState === WebSocket.OPEN) {
      this.ws.send(JSON.stringify(cmd));
    }
  }
}
