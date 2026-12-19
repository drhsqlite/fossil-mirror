# Managing Server Load

A Fossil server is very efficient and normally presents a very light
load on the server.  The Fossil [self-hosting server][sh] is a 1/24th
slice VM at [Linode.com][lin] hosting 65 other repositories in addition
to Fossil, including some very high-traffic sites such as
<http://www.sqlite.org> and <http://system.data.sqlite.org>. This small
VM has a typical load of 0.05 to 0.1. A single HTTP request to Fossil
normally takes less than 10 milliseconds of CPU time to complete, so
requests can be arriving at a continuous rate of 20 or more per second,
and the CPU can still be mostly idle.

However, there are some Fossil web pages that can consume large amounts
of CPU time, especially on repositories with a large number of files or
with long revision histories.  High CPU usage pages include
[`/zip`](/help/zip), [`/tarball`](/help/tarball),
[`/annotate`](/help/annotate), and others.  On very large repositories,
these commands can take 15 seconds or more of CPU time.  If these kinds
of requests arrive too quickly, the load average on the server can grow
dramatically, making the server unresponsive.

Fossil provides two capabilities to help avoid server overload problems
due to excessive requests to expensive pages:

1.  An optional cache is available that remembers the 10 most recently
    requested `/zip` or `/tarball` pages and returns the precomputed
    answer if the same page is requested again.

2.  Page requests can be configured to fail with a
    “[503 Server Overload][503]” HTTP error if any request is
    received while the host load average is too high.

Both of these load-control mechanisms are turned off by default, but
they are recommended for high-traffic sites. Users with [admin
permissions](caps/index.md) are exempt from these restrictions,
provided they are logged in before the load gets too high (login is
disabled under high load).

The webpage cache is activated using the [`fossil cache init`](/help/cache)
command-line on the server.  Add a `-R` option to
specify the specific repository for which to enable caching.  If running
this command as root, be sure to “`chown`” the cache database to give
the Fossil server write permission for the user ID of the web server;
this is a separate file in the same directory and with the same name as
the repository but with the “`.fossil`” suffix changed to “`.cache`”.

To activate the server load control feature visit the Admin → Access
setup page in the administrative web interface; in the “**Server Load
Average Limit**” box enter the load average threshold above which “503
Server Overload” replies will be issued for expensive requests.  On the
self-hosting Fossil server, that value is set to 1.5, but you could
easily set it higher on a multi-core server.

The maximum load average can also be set on the command line using
commands like this:

    fossil setting max-loadavg 1.5
    fossil all setting max-loadavg 1.5

The second form is especially useful for changing the maximum load
average simultaneously on a large number of repositories.

Note that this load-average limiting feature is only available on
operating systems that support the [`getloadavg()`][gla] API.  Most
modern Unix systems have this interface, but Windows does not, so the
feature will not work on Windows.

Because Linux implements `getloadavg()` by accessing the `/proc/loadavg`
virtual file, you will need to make sure `/proc` is available to the
Fossil server. The most common reason for it to not be available is that
you are running a Fossil instance [inside a `chroot(2)`
jail](./chroot.md) and you have not mounted the `/proc` virtual file
system inside that jail. On the [self-hosting Fossil repositories][sh],
this was accomplished by adding a line to the `/etc/fstab` file:

    chroot_jail_proc /home/www/proc proc ro 0 0

The `/home/www/proc` pathname should be adjusted so that the `/proc`
component is at the root of the chroot jail, of course.

To see if the load-average limiter is functional, visit the
[`/test-env`][hte] page of the server to view the current load average.
If the value for the load average is greater than zero, that means that
it is possible to activate the load-average limiter on that repository.
If the load average shows exactly "0.0", then that means that Fossil is
unable to find the load average. This can either be because it is in a
`chroot(2)` jail without `/proc` access, or because it is running on a
system that does not support `getloadavg()` and so the load-average
limiter will not function.

The same check can be made from the command line with
[`fossil test-loadavg`](/help/test-loadavg). Fossil 2.28 and
earlier, when built with a compiler which rejects implicit function
declarations, such as GCC 14 or later and Clang 16 or later, were built
without load-average support even on systems which have
`getloadavg()`. On those builds the load average always shows as 0.0
and `max-loadavg` has no effect. Rebuild from newer sources, running
`./configure` again, to fix that.

## Load Limits and Robots

Many of the requests which push the load up come from robots walking
the site. Some details of how the load limit behaves exist mainly to
deal with them:

*   The "503 Server Overload" page is self-contained. It uses no skin and
    loads no stylesheet, script, or icon, so refusing a request does not
    cause the client to make further requests. It also has a
    `Retry-After` header, which some robots honor.

*   A few pages, such as [`/chat`](./chat.md), are exempt from the load
    limit so that they keep working when the load is high, and so are
    the stylesheet and the scripts they need. Robots request the
    stylesheet on almost every page they visit, though. So, while the
    load is above the limit, the stylesheet and scripts are only served
    to clients which are logged in (including as "anonymous"), have
    passed the robot captcha, or have presented an access token.
    Other clients get the "503 Server Overload" reply.

*   The [`robot-restrict-load`](/help/robot-restrict-load) setting
    adds a second, lower threshold. Above that load average, the
    [robot defenses](./antibot.wiki) restrict all pages, as if the
    [`robot-restrict`](/help/robot-restrict) setting were "`*`", so
    every client which has not already passed the captcha must pass it
    before it sees anything other than the login page. People pass it
    once, but a crawler that spreads its requests over many IP
    addresses must pass it once per address. Below that load
    average, the `robot-restrict` setting is applied as usual. For
    example, on the self-hosting server, with `max-loadavg` at 1.5, a
    `robot-restrict-load` of 1.0 would be a reasonable choice.

[503]: http://www.w3.org/Protocols/rfc2616/rfc2616-sec10.html#sec10.5.4
[hte]: /help/www/test-env
[gla]: https://linux.die.net/man/3/getloadavg
[lin]: http://www.linode.com
[sh]:  ./selfhost.wiki
