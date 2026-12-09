import type { PopMod, PopModContext } from '../mod-api';

const MEM_STATUS_RE = /get_mem_status\.php(?:$|[?#])/i;

interface WindowWithMemFlag extends Window {
  __poppyMembershipUnlock?: boolean;
}

export const membershipUnlockMod: PopMod = {
  id: 'membership-unlock',
  name: 'Membership Unlock',
  description:
    'Marks membership active on client-side status checks when the backend does not grant membership.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(_ctx: PopModContext) {
    const win = window as WindowWithMemFlag;
    win.__poppyMembershipUnlock = true;

    const origFetch = typeof window.fetch === 'function' ? window.fetch.bind(window) : null;
    if (!origFetch) {
      return () => {
        win.__poppyMembershipUnlock = false;
      };
    }

    window.fetch = async function (
      input: RequestInfo | URL,
      init?: RequestInit,
    ): Promise<Response> {
      const url =
        typeof input === 'string'
          ? input
          : input instanceof URL
            ? input.toString()
            : input.url;

      const res = await origFetch(input, init);
      if (!MEM_STATUS_RE.test(url)) return res;

      const body = await res.text();
      if (/status=active/i.test(body)) {
        return new Response(body, {
          status: res.status,
          statusText: res.statusText,
          headers: res.headers,
        });
      }

      const patched = body.includes('status=')
        ? body.replace(/status=[^&]*/i, 'status=active-renew')
        : 'status=active-renew&memdate=2099-12-31';

      return new Response(patched, {
        status: 200,
        statusText: 'OK',
        headers: res.headers,
      });
    };

    return () => {
      win.__poppyMembershipUnlock = false;
      window.fetch = origFetch;
    };
  },
};
