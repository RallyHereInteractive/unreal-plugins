# RallyHere Agent Bridge

A developer-only plugin that lets terminal tools and AI agents inspect and drive the Rally Here SDK inside a
running game client or dedicated server. It has two parts:

- `Source/` - the `RallyHereAgentBridge` module. It serves JSON over HTTP on the loopback interface from inside
  the game process: status, login, authenticated calls to the Rally Here web API, reflective calls into the
  `RallyHereIntegration` subsystems, recent log lines and events, console commands and automation tests.
- `Tools/rh-agent.ps1` - an optional PowerShell launcher and client. It starts a project headless with the
  bridge enabled and wraps every endpoint in a subcommand that prints one compact JSON document.

The module depends on the engine, `RallyHereAPI` and `RallyHereIntegration` only. It does not need ImGui or the
`RallyHereDebugTool` plugin.

## Enabling it

1. Enable the plugin for the project. It is not enabled by default:

       { "Name": "RallyHereAgentBridge", "Enabled": true }

2. Start the game, a dedicated server or the editor in `-game` mode with `-rh.agentbridge` (port 28080) or
   `-rh.agentbridge=<port>` on the command line.

Without the command line switch the module does nothing: no listener, no log capture, no tick. It also does
nothing in commandlets.

## Build configurations

`RallyHereAgentBridge` is a `DeveloperTool` module, the same module type `RallyHereDebugTool` uses. Unreal Build
Tool only builds `DeveloperTool` modules for targets with `bBuildDeveloperTools` set, which by default means:

| Target type | Debug, DebugGame, Development | Test | Shipping |
| --- | --- | --- | --- |
| Editor | built | n/a | n/a |
| Game, Client, Server | built | not built | not built |

So the code is absent from Shipping and Test binaries by default. Do not add `RallyHereAgentBridge` to the
dependencies of a runtime module, that would force it into every configuration (and fail to link where it is not
built). If a target explicitly sets `bBuildDeveloperTools = true` for Shipping, the module is compiled, but
`StartupModule` returns immediately under `UE_BUILD_SHIPPING` and the listener can not be started.

## Security model

The bridge can run any console command and call the web API with the logged in player's credentials, so treat a
process that has it enabled as fully controllable by anything that can reach the port.

- Never active by default. It needs both the plugin enabled and the `-rh.agentbridge` switch.
- Not part of Shipping or Test builds (see above).
- Loopback only. The engine HTTP server binds to localhost, and every request whose peer address is not a
  loopback address is refused with 403. Do not change `[HTTPServer.Listeners]` to expose the port.
- Requests with an `Origin` header are refused, and the `Host` header must name a loopback address. This blocks
  cross-site requests and DNS rebinding from web pages open on the same machine.
- There is no authentication between local processes: any local process running as any user can use the port.
  Do not enable the bridge on shared or untrusted machines.
- Access tokens, refresh tokens and client secrets are replaced with `<redacted>` in `/api`, `/call` and
  `/object` output unless the request sets `redact` to false.

## Endpoints

All bodies and responses are JSON. Handlers run on the game thread and never block it: requests that wait for an
async result are parked and completed from the SDK callback, or answered with 504 at their timeout.

| Endpoint | Notes |
| --- | --- |
| `GET /help` | Endpoint list. |
| `GET /status` | Role, world, environment id, base URL, per local player login state, player uuid and sessions. |
| `POST /exec` | `{command}`. Runs a console command, returns the output device text and the log lines it produced. |
| `POST /login` | `{player?, id?, type?, token?, refreshToken?, auto?, acceptEULA?, acceptTOS?, acceptPP?, timeout?}`. `auto` uses `AUTH_LOGIN=` etc. from the command line. Always 200 once the login finished, check `success` and `result`. |
| `POST /logout` | `{player?, timeout?}` |
| `POST /api` | `{method?, path, query?, body?, headers?, auth?, player?, timeout?, redact?}`. Goes through the SDK request queue, retry manager and auth context, so an expired token is refreshed and the request retried exactly as in the game. Bridge status 200 means the API answered; the API status is in `status`. |
| `GET /subsystems[?target=]` | Lists callable Rally Here objects, or the functions and parameters of one. Targets are `GameInstance`, `LocalPlayer<N>`, `Root.Property` (for example `LocalPlayer0.SessionSubsystem`), `Root.Getter`, or the `object` path returned by an earlier call. |
| `GET /object?target=[&getters=1]` | Reflected properties of an object, with `getters=1` also the results of its parameterless pure getters. |
| `POST /call` | `{target, function, args?, timeout?, wait?, redact?}`. Calls a BlueprintCallable function. Arguments are matched by parameter name. `FRHAPI_*` structs use the web API JSON format, objects are passed by target name or object path. If the function takes a delegate, the request waits for it and returns its parameters; `"<DelegateParam>": false` skips waiting for that delegate. The `BLUEPRINT_` prefix may be omitted. |
| `GET /events?since=&limit=&category=&contains=&verbosity=&type=&wait=` | Ring buffer of the last 5000 `LogRallyHere*`, `LogRH*`, `LogOnline*` and `LogAutomation*` lines plus events `login_complete`, `logout`, `session_added`, `session_updated`, `session_removed`. Pass the returned `next` as `since`; `wait` long-polls. |
| `POST /test` | `{filter, timeout?}`. Runs automation tests by name prefix in this process and returns per test results. |
| `POST /quit` | Requests a clean engine exit. |

### Examples with curl

    curl http://127.0.0.1:28080/status
    curl -X POST http://127.0.0.1:28080/login -d '{"id":"my-test-player"}'
    curl -X POST http://127.0.0.1:28080/api -d '{"method":"GET","path":"/config/v1/time/utc"}'
    curl -X POST http://127.0.0.1:28080/call -d '{"target":"GameInstance.ConfigSubsystem","function":"RefreshServerTimeCache"}'
    curl "http://127.0.0.1:28080/events?since=0&verbosity=Warning"
    curl -X POST http://127.0.0.1:28080/quit -d '{}'

## Tools/rh-agent.ps1

Windows PowerShell launcher and client. Exit code 0 = ok, 1 = failed (bridge error, failed login, failed tests),
2 = usage, 3 = no running instance.

- The project comes from `-Project <path to .uproject>`, the `RH_AGENT_PROJECT` environment variable, or the
  single `.uproject` in the current directory or one of its parents.
- The engine comes from `-EngineDir <path to Engine>`, the `RH_ENGINE_DIR` environment variable, or the `Engine`
  directory the plugin is installed under.
- Instance state and logs are kept in `<project>/Saved/AgentBridge`.

Quick start, run from the project directory:

    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 build
    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 start -Login my-test-player
    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 status
    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 api GET /config/v1/time/utc
    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 call GameInstance.ConfigSubsystem RefreshServerTimeCache
    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 test RHAutomation.Live
    powershell -ExecutionPolicy Bypass -File <plugin>\Tools\rh-agent.ps1 stop

| Command | What it does |
| --- | --- |
| `build [-Target t] [-Platform p] [-Configuration c]` | Builds a target, by default `<ProjectName>Editor Win64 Development`. Uses `-WaitMutex`, so it waits for other builds on the same engine. Log: `Saved/AgentBridge/build.log`. |
| `start [-Server] [-Environment <id>] [-Login <anon id>] [-Port n] [-Map m] [-ExtraArgs ...]` | Launches `UnrealEditor-Cmd.exe <uproject> -game` (or `-server`) with `-nullrhi -nosound -unattended`, waits for the bridge and prints its port. `-Login` also logs local player 0 in. `-Environment` is passed as `-rh.env=`; without it the project's default environment is used. |
| `stop [-Force]` | `POST /quit`, waits for the process to exit, kills it if it does not. |
| `status` | Process state plus the bridge `/status` document. |
| `exec "<console command>"` | Runs a console command. |
| `login <anon id>` / `logout` | Drives `URH_LocalPlayerLoginSubsystem`, returns when the login or logout has completed. |
| `api <METHOD> <path> [-Query "a=b"] [-Body <json>] [-Auth auto\|player\|instance\|none]` | Authenticated pass-through to the Rally Here web API. |
| `subsystems [<target>]` | Lists callable Rally Here objects, or the functions and parameters of one. |
| `object <target> [-Getters]` | Reflected properties of an object. |
| `call <target> <function> [-Body <json args>]` | Calls a BlueprintCallable function and waits for its delegate. |
| `events [-Since n] [-Wait s] [-Category c] [-Contains t] [-Verbosity v] [-Type log\|event]` | Recent Rally Here log lines and notable events. |
| `test <filter>` | Runs automation tests by name prefix in the running instance, or in a temporary one if none is running. |
| `logs [-Tail n] [-Pattern <regex>]` | Tail of the instance log file (`Saved/AgentBridge/<name>.log`). |
| `raw <GET\|POST> <path> [-Body <json>]` | Any bridge endpoint. |

`-Name <instance>` selects the instance (default `default`), so a client and a server can run side by side:
`start -Name server -Server` then `status -Name server`.

Shell notes:

- `-BodyFile <path>` reads the JSON body from a file; use it when shell quoting mangles `-Body`.
- Git Bash rewrites arguments that start with `/` into Windows paths. Write API paths without the leading slash
  (`api GET config/v1/kv`) or set `MSYS_NO_PATHCONV=1`.
- Model structs (`FRHAPI_*`) in `call` arguments use the web API JSON field names
  (`{"CreateParams":{"session_type":"party"}}`).
- `start` does not capture stdout; the full log is `Saved/AgentBridge/<name>.log` (`logs` reads it).

## Live automation tests

`Source/Private/Tests/RH_AgentBridgeLiveTests.cpp` holds the `RHAutomation.Live.*` specs (environment, anonymous
login, KVs, server time, linked platforms, session create and leave). They run against whatever environment the
instance is configured for and need a client instance with a local player. The login id comes from
`-RHAutomationLiveLogin=<id>` or `-AUTH_LOGIN=<id>` on the command line (`rh-agent.ps1 start -Login <id>` passes
both). Nothing environment specific is compiled in; a test that cannot pass because the environment lacks
configuration fails with a message that says so. The specs are compiled only with `WITH_DEV_AUTOMATION_TESTS`.
