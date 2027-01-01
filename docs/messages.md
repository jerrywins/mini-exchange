# Message format (version 1)

The code is in `server/message.cpp`.

All numbers are stored lowest byte first. Prices are in paise. Every message starts with:

| Field | Bytes | Meaning |
|---|---|---|
| length | 4 | Bytes after this field, from 1 to 1024 |
| type | 1 | See below |

A wrong length, unknown type or wrong body size closes the connection.

## Client to server

| Type | Name | Body, in order (bytes) |
|---|---|---|
| 1 | New order | id (8), stock (2), side (1), order type (1), price (8), quantity (8) |
| 2 | Cancel | id (8), order id (8) |
| 3 | Balance | id (8) |
| 4 | Order status | id (8), order id (8) |
| 10 | Login | version (1), user (4), token (32) |

Login must be the first message, within 5 seconds. A new login closes the user's older
connection. The user is then fixed for the connection, so other
messages do not carry it.

## Server to client

| Type | Name | Body, in order (bytes) |
|---|---|---|
| 1 | Accepted | request (8), order (8), stock (2), side (1), price (8), quantity (8) |
| 2 | Rejected | request (8), order (8), reason (1) |
| 3 | Filled | request (8), order (8), stock (2), side (1), price (8), quantity (8), left (8) |
| 4 | Cancelled | request (8), order (8), quantity (8), reason (1) |
| 5 | Cash | request (8), free (8), held (8) |
| 6 | Shares | request (8), stock (2), free (8), held (8) |
| 7 | Order | request (8), order (8), stock (2), side (1), price (8), quantity (8), left (8), filled (8), value (8) |
| 8 | Done | request (8). No more replies for this request |
| 20 | Login OK | last request id used (8) |
| 21 | Login failed | empty |
| 22 | Not leader | place of the leader in the group, from 0 (1). 255 if not known. Then the connection closes |

Replies come in the order the requests were sent. In "Filled", request 0 means a waiting order was hit by someone else. These can be missed
while the client is disconnected, so ask for the order status after a reconnect.

## Reconnect rule

1. Connect and log in again. In a group, try the servers one after another until one accepts.
2. Resend every unanswered request, oldest first, with the same ids.
3. Then send new ones.

Skipping step 2 is not safe: once a higher id is handled, a lower one that never arrived
can no longer be sent. A client may have at most 500 unanswered requests, which is below
the 1,000 results the engine keeps.

A login waits until everything the user sent before is handled, so "last request id used" is
right even if an old connection had requests on the way.

## Between the servers

`server/links.cpp`. Every server opens one connection to each other server and only sends on it.

1. **Hello:** length (4), `MXG1` (4), from (1), to (1), size of the group (1), hash of the
   starting accounts (8), secret. A server with another secret or other accounts is turned away.
2. **Raft messages:** length (4), kind (1), from (1), to (1), ok (1), term (8), index (8), log
   term (8), commit (8), hint (8), spare (6), number of entries (8), entries (49 each), then the
   state for a snapshot.

A broken connection loses messages. Raft expects that and sends again.
