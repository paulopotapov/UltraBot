import js from "@eslint/js";
import globals from "globals";
import jsxA11y from "eslint-plugin-jsx-a11y";
import reactHooks from "eslint-plugin-react-hooks";
import tseslint from "typescript-eslint";

export default tseslint.config(
  { ignores: ["dist", "dist-demo", "test-results", "playwright-report", "screenshots"] },
  js.configs.recommended,
  ...tseslint.configs.strict,
  {
    files: ["src/**/*.{ts,tsx}", "demo/**/*.tsx", "demo/store.ts", "demo/server.ts"],
    plugins: { "react-hooks": reactHooks },
    extends: [jsxA11y.flatConfigs.strict],
    languageOptions: { globals: globals.browser },
    rules: { ...reactHooks.configs.recommended.rules },
  },
  {
    // Tables carry explicit roles because the phone layout changes their CSS
    // display, which otherwise drops the table semantics.
    files: ["src/ui/DataTable.tsx", "src/ui/LineChart.tsx"],
    rules: { "jsx-a11y/no-redundant-roles": "off", "jsx-a11y/no-interactive-element-to-noninteractive-role": "off", "jsx-a11y/no-noninteractive-tabindex": "off", "jsx-a11y/no-noninteractive-element-interactions": "off" },
  },
  { files: ["public/theme.js"], languageOptions: { globals: globals.browser }, rules: { "no-var": "off", "@typescript-eslint/no-unused-vars": "off" } },
);
