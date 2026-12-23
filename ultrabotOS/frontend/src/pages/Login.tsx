import { useState } from "react";
import { login, messageOf } from "../api/client";
import type { Session } from "../api/types";
import { Button, Field, Notice, useAction } from "../ui/bits";

export function Login({ reason, onSignedIn }: { reason: string | undefined; onSignedIn: (s: Session) => void }) {
  const [username, setUsername] = useState("");
  const [password, setPassword] = useState("");
  const act = useAction();
  return (
    <main className="login">
      <form
        onSubmit={(e) => {
          e.preventDefault();
          void act.run(async () => onSignedIn(await login(username, password)));
        }}
      >
        <h1>
          <img src="/icon.svg" alt="" width="34" height="34" />
          ultrabotOS
        </h1>
        <p>Fleet management for UltraBot hospital robots.</p>
        {reason && act.error === null && <Notice tone="off">{reason}</Notice>}
        {act.error !== null && (
          <Notice tone="bad" title="Not signed in">
            {messageOf(act.error)}
          </Notice>
        )}
        <Field label="Username">
          {(ids) => <input {...ids} value={username} onChange={(e) => setUsername(e.target.value)} autoComplete="username" autoCapitalize="none" spellCheck={false} required />}
        </Field>
        <Field label="Password">
          {(ids) => <input {...ids} type="password" value={password} onChange={(e) => setPassword(e.target.value)} autoComplete="current-password" required />}
        </Field>
        <Button kind="primary" type="submit" busy={act.busy}>
          {act.busy ? "Signing in" : "Sign in"}
        </Button>
      </form>
    </main>
  );
}
