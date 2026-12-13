# Parallel agent work

Use one Git worktree and one task branch per agent. The coordinator claims shared resources and stores handoff messages for all linked worktrees of this clone. It uses Python 3’s standard library and a SQLite database in Git’s common directory.

## Assign work

1. A lead records the base commit, assigns file ownership where tasks could overlap, and names one integrator for each destination branch. Use unique task branch names such as `agents/ble-logging`.
2. Give each agent the absolute path to the same `coordinate.py` in the primary checkout. Run it from the worktree being coordinated, or from the primary checkout while provisioning a new worktree with an absolute path. Use `new-id` once per session and keep the returned ID for the task.
3. Claim the new branch and its worktree path in one command before running `git worktree add -b`. Hold both for the duration of edits, commits, and local verification. If an agent provisions a worktree for someone else, use the receiving agent’s ID with their agreement.
4. Release claims when finished and send the integrator a handoff containing the branch, exact commit, checks run, and any remaining issue. The integrator claims the destination branch and its worktree before merging or cherry-picking. Check the destination tip again after acquiring the claim.

## Resource names

| Resource | Use |
| --- | --- |
| `branch:<short-name>` | Creating, advancing, rewriting, or deleting a local branch. Use `branch:main` for the local `main` branch. |
| `worktree:<path>` | Checkout, index, and file edits at a worktree. Use `worktree:.` from its root or supply the absolute path before creation. |
| `hardware:player-piano` | Uploading firmware or using the physical piano, including serial and OTA testing. |
| `shared:origin` | Fetching, pushing, or changing the `origin` remote during coordinated work. |
| `shared:<name>` | Other shared state. Agree on one name per resource, such as a test service or shared fixture path. |

Named resources ignore case. Worktree keys resolve paths, including Windows case normalization. Keys are exclusive and independent. When an operation touches several resources, claim them together before writing. Keep scratch outputs and PlatformIO build state inside the task worktree where practical. For clone-wide cleanup or synchronization across many branches, pause tasks and have the lead coordinate the operation before starting it.

## Example

The example starts in the primary checkout and gives the agent its own worktree. Substitute the base commit and send a direct handoff by adding `--to` with the integrator’s ID.

```powershell
$coord = (Resolve-Path '.agents/coordinate.py').Path
$agent = python $coord new-id ble-logging
$branch = 'agents/ble-logging'
$tree = Join-Path (Split-Path -Parent (Get-Location).Path) 'Player Piano - ble logging'
$base = git rev-parse HEAD
python $coord claim --agent $agent "branch:${branch}" "worktree:${tree}"
if ($LASTEXITCODE -ne 0) { throw 'Could not claim the branch and worktree.' }
git worktree add -b $branch $tree $base
if ($LASTEXITCODE -ne 0) { throw 'Worktree creation failed. Inspect before releasing the claims.' }
Set-Location -LiteralPath $tree
python $coord inbox --agent $agent
# Edit, verify, and commit only in this task worktree.
$commit = git rev-parse HEAD
python $coord release --agent $agent --message "${branch} commit ${commit} is ready for integration." "branch:${branch}" 'worktree:.'
```

`status` lists current owners. `post --agent ID --to ID "message"` sends to one agent. Omit `--to` to broadcast. `inbox --agent ID --after N` returns messages newer than the last processed ID. Poll at handoff points or while waiting on a blocked resource. `release --message` records the handoff and releases the claimed resources in the same transaction.

If a claim is contested, the command exits with code 3 and names the owner. Contact that agent or wait before touching the resource. Claims have no automatic expiry. If a session is abandoned, the lead first confirms that its process has stopped and checks for an in-progress Git operation or uncommitted work. Then use `recover --agent LEAD_ID --owner STOPPED_ID --reason "verified the worktree and stopped process" RESOURCE` to release the recorded owner’s claim and broadcast the recovery.

The protocol is cooperative. Direct edits, IDE actions, and Git commands can bypass it. A resumed agent must check ownership before resuming writes. Agents in separate clones or on different machines need a shared coordinator. Store work status and commit IDs in messages and keep credentials out.
