import React, { createContext, useContext, useEffect, useRef, useState, useCallback } from "react";
type MessageCallback = (message: JSON) => void;
type ApiSubscriptHandler = {type: string, cb: MessageCallback};

type WebSocketContextType = {
  sendMessage: (msg: object) => boolean;
  subscribe: (type: string, cb: MessageCallback) => ApiSubscriptHandler;
  unsubscribe: (type: string, cb: MessageCallback) => void;
  connected: boolean;
  lastSync: Date;
}

const WebSocketContext = createContext<WebSocketContextType | undefined>(undefined)

export const useWebSocket = () => {
  const ctx = useContext(WebSocketContext)
  if (!ctx) throw new Error("useWebSocket must be used within ConnectionManager")
  return ctx
}

export const ConnectionManager: React.FC<{ children: React.ReactNode }> = ({ children }) => {
  const socket = useRef<WebSocket | null>(null);
  const [connected, setConnected] = useState<boolean>(false);
  const [lastSync, setLastSync] = useState<Date>(new Date());
  const callbacks = useRef<Map<string, Set<MessageCallback>>>(new Map());

  // Subscribe to a message type
  const subscribe = useCallback((type: string, cb: MessageCallback) => {
    if (!callbacks.current.has(type)) callbacks.current.set(type, new Set())
    callbacks.current.get(type)!.add(cb);
    return {type, cb};
  }, []);

  // Unsubscribe from a message type
  const unsubscribe = useCallback((type: string, cb: MessageCallback) => {
    // Just process the unsubscribe
    removeApiSubscription(type, cb);
  }, []);

  const removeApiSubscription = useCallback((type: string, cb: MessageCallback) => {
    callbacks.current.get(type)?.delete(cb);
    if (callbacks.current.get(type)?.size === 0) {
      callbacks.current.delete(type);
    }
    console.debug(`Unsubscribed from ${type}`);
  }, []);

  // Try to reconnect if the connection is lost
  const connectWS = () => {
    if (socket.current && socket.current.readyState === WebSocket.OPEN) { return; }

    // The socket is next to this page, also when another system relays the page
    // under its own address. VITE_WS_URL is only for the dev server; in a build it
    // would fix one IP forever.
    const devHost = import.meta.env.DEV && import.meta.env.VITE_WS_URL;
    const url = devHost ? new URL(`ws://${devHost}/ws`) : new URL("ws", window.location.href);
    url.protocol = url.protocol === "https:" || url.protocol === "wss:" ? "wss:" : "ws:";
    console.log("Checking connection to ESP32 at ", url.href);
    socket.current = new WebSocket(url);
    if (!socket.current) {
      console.error("Failed to create WebSocket connection");
      setTimeout(connectWS, 2000);
      return;
    }
    console.log("WebSocket connection created, waiting for open...");
    socket.current.onopen = () => {
      setConnected(true);
      console.log("WebSocket connection established");
    };
    socket.current.onmessage = handleWSMessages;
    socket.current.onclose = () => {
      setConnected(false);
      console.log("WebSocket connection closed. Attempting to reconnect...");
      setTimeout(connectWS, 1000);
    };
  };

  // Handles received messages
  const handleWSMessages = async (event: MessageEvent) => {
    setLastSync(new Date());
    const data = JSON.parse(event.data);

    const apiResponse = data.api_response;
    if (apiResponse) {
      if (data.status === false) {
        console.error(`The controller refused "${apiResponse}"`);
      }
      callbacks.current.get(`response:${apiResponse}`)?.forEach((cb: MessageCallback) => cb(data));
      return;
    }

    const hasSettingsPayload =
      typeof data.water_cost_per_liter === "number" ||
      (data.seasonal_settings && typeof data.seasonal_settings === "object");

    if (hasSettingsPayload) {
      console.debug("Received settings update payload:", data);
      window.dispatchEvent(new CustomEvent("settings:broadcast", { detail: data }));
    }

    const apiData = data.api_data;
    if (apiData) {
      console.debug(`Received message of type: ${apiData},`, data);
      callbacks.current.get(apiData)?.forEach((cb: MessageCallback) => cb(data));
    }
  };

  // Connect on mount
  useEffect(() => {
    connectWS();
    
    return () => {
      socket.current?.close();
    }
  }, [])

  // Send function
  const sendMessage = useCallback((msg: object) => {
    if (socket.current?.readyState === WebSocket.OPEN) {
      socket.current.send(JSON.stringify(msg))
      return true;
    }
    return false;
  }, [connected]);

  return (
    <WebSocketContext.Provider value={{ sendMessage, subscribe, unsubscribe, connected, lastSync }}>
      {children}
    </WebSocketContext.Provider>
  );
}