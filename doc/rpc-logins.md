# Limit RPC commands by login

Give each program its own RPC login. For example, run
`python3 share/rpcauth/rpcauth.py shop` and copy the generated `rpcauth=`
line into `pivx.conf`. Give the program the login name and generated
password. Add the matching lines below to the configuration and restart.
Use the name in the example when generating each login.

Run the program as a different operating system user. Keep the server's
cookie file and `pivx.conf` private. Treat anyone who can read them as
having access to every command. REST has no login and these lists do
not restrict it. Older versions ignore both switches. Check the startup
log for the effective permissions before giving a program access.

Each example sets `rpcwhitelistdefault=0` so the owner's cookie login
keeps all commands. **Every other unlisted login also keeps all commands.**
If you combine examples, set the default only once.

## Shop

Create receiving addresses and check payments.

```ini
rpcwhitelistdefault=0
rpcwhitelist=shop:getnewaddress,getnewshieldaddress,listreceivedbyaddress,listreceivedbyshieldaddress
```

## Block explorer

Look up blocks, transactions and unspent outputs.

```ini
rpcwhitelistdefault=0
rpcwhitelist=explorer:getblockhash,getblock,getrawtransaction,gettxout
```

## Server for a phone app

Supply chain data, check fees and relay transactions signed by the phone.
Omit `sendrawtransaction` to allow checks without relay.

```ini
rpcwhitelistdefault=0
rpcwhitelist=phone:getblockchaininfo,getcompactblocks,getsaplingtreestate,testmempoolaccept,sendrawtransaction
```

## How the lists work

* Allowing a command allows **all its arguments**. For example,
  `signrawtransaction` can sign with the wallet's keys.
* Names are case-sensitive. Separate commands with commas or spaces.
  Repeated lists for one login allow only commands present in every list.
  A login name alone allows nothing. All passwords for one login share its list.
* Without either option, every login can call every command. With any list,
  the default changes to 1. This denies all commands to unlisted logins,
  including `__cookie__` when cookie authentication is in use.
  Write `0` or `1` for `rpcwhitelistdefault` because a word such as `true`
  counts as `0` and allows unlisted logins to use every command.
* An unknown login prevents startup. An unknown command produces a warning.
  Available commands depend on the build and whether the wallet is enabled.
* If one method in a batch is refused, none of the calls run. Refused calls
  get error -38 and other valid calls get -39. Notifications have no reply.
