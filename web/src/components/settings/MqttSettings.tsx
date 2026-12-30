"use client"

import React, { useEffect, useState } from "react";
import { Card, CardContent, CardHeader, CardTitle } from "../ui/card";
import { Button } from "../ui/button";
import { Label } from "../ui/label";
import { Input } from "../ui/input";
import { Switch } from "../ui/switch";
import { useWebSocket } from "../connection-manager/ConnectionManager";

type MqttStatus = {
    enabled: boolean;
    host: string;
    port: number;
    username: string;
    has_password: boolean;
    connected: boolean;
    base_topic: string;
};

type MqttDraft = { enabled: boolean; host: string; port: string; username: string; password: string };

const toDraft = (status: MqttStatus): MqttDraft => ({
    enabled: status.enabled,
    host: status.host,
    port: String(status.port),
    username: status.username,
    password: "",
});

export default function MqttSettings() {
    const { subscribe, unsubscribe, sendMessage } = useWebSocket();
    const [status, setStatus] = useState<MqttStatus | null>(null);
    const [draft, setDraft] = useState<MqttDraft | null>(null); // null while there are no unsaved edits
    const [error, setError] = useState("");

    useEffect(() => {
        const statusHandler = subscribe("mqtt_status", (data: any) => setStatus(data as MqttStatus));
        const responseHandler = subscribe("response:set_mqtt_config", (data: any) => {
            if (data.status) {
                setDraft(null);
                setError("");
            } else {
                setError("The controller refused these settings.");
            }
        });
        return () => {
            unsubscribe(statusHandler.type, statusHandler.cb);
            unsubscribe(responseHandler.type, responseHandler.cb);
        };
    }, [subscribe, unsubscribe]);

    if (!status) return null;

    const form = draft ?? toDraft(status);
    const edit = (changes: Partial<MqttDraft>) => {
        setError("");
        setDraft({ ...form, ...changes });
    };

    const save = () => {
        const port = Number(form.port);
        if (form.enabled && !form.host.trim()) {
            setError("Enter the broker address.");
            return;
        }
        if (!Number.isInteger(port) || port < 1 || port > 65535) {
            setError("The port must be between 1 and 65535.");
            return;
        }
        const sent = sendMessage({
            api_handler: "set_mqtt_config",
            enabled: form.enabled,
            host: form.host.trim(),
            port,
            username: form.username,
            // An empty field keeps the saved password, unless the username was removed too
            ...(form.password || !form.username ? { password: form.password } : {}),
        });
        if (!sent) setError("The controller is not connected.");
    };

    const connection = !status.enabled ? "Off" : status.connected ? "Connected" : "Not connected";

    return (
        <Card className="border-blue-200">
            <CardHeader>
                <CardTitle className="text-blue-900 flex items-center justify-between">
                    MQTT
                    <Switch
                        checked={form.enabled}
                        onCheckedChange={(enabled: boolean) => edit({ enabled })}
                        aria-label="Enable MQTT"
                        className="data-[state=checked]:bg-blue-600"
                    />
                </CardTitle>
            </CardHeader>
            <CardContent className="space-y-3">
                <div className="text-sm text-blue-700">
                    Status: <strong>{connection}</strong>
                </div>
                <div className="space-y-1">
                    <Label htmlFor="mqtt-host" className="text-blue-800">Broker address</Label>
                    <Input id="mqtt-host" value={form.host} placeholder="192.168.1.10"
                        onChange={(e: React.ChangeEvent<HTMLInputElement>) => edit({ host: e.target.value })} />
                </div>
                <div className="space-y-1">
                    <Label htmlFor="mqtt-port" className="text-blue-800">Port</Label>
                    <Input id="mqtt-port" type="number" min="1" max="65535" value={form.port}
                        onChange={(e: React.ChangeEvent<HTMLInputElement>) => edit({ port: e.target.value })} />
                </div>
                <div className="space-y-1">
                    <Label htmlFor="mqtt-username" className="text-blue-800">Username</Label>
                    <Input id="mqtt-username" autoComplete="off" value={form.username}
                        onChange={(e: React.ChangeEvent<HTMLInputElement>) => edit({ username: e.target.value })} />
                </div>
                <div className="space-y-1">
                    <Label htmlFor="mqtt-password" className="text-blue-800">Password</Label>
                    <Input id="mqtt-password" type="password" autoComplete="new-password" value={form.password}
                        placeholder={status.has_password ? "Saved. Type to replace it." : ""}
                        onChange={(e: React.ChangeEvent<HTMLInputElement>) => edit({ password: e.target.value })} />
                </div>
                {error && <p role="alert" className="text-sm text-red-700">{error}</p>}
                <Button onClick={save} disabled={!draft} className="w-full bg-blue-600 hover:bg-blue-700">
                    Save MQTT settings
                </Button>
                <p className="text-xs text-blue-600">Topics start with {status.base_topic}</p>
            </CardContent>
        </Card>
    );
}
