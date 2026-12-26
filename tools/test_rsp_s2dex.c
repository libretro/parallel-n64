/* test_rsp_s2dex -- what S2DEX has done already, and the lists it runs where
 * it has not (Graphics/RSP/rsp_s2dex.h).
 *
 *  - a texture or a list is done once, by the flag under its mask;
 *  - a place a list makes up stays within the four words;
 *  - G_SELECT_DL's address is of both commands, and a texture rectangle is
 *    not taken for one.
 *
 * C89. */
#include <stdio.h>
#include <string.h>

#include "../Graphics/RSP/rsp_s2dex.h"

static int failed;

#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

int main(void)
{
   /* the four, and a word each side that is no-one's */
   uint32_t words[6];
   uint32_t *status = words + 1;
   uint32_t place;

   memset(words, 0xa5, sizeof(words));
   rsp_s2dex_reset_status(status);
   CHECK(words[0] == 0xa5a5a5a5u && words[5] == 0xa5a5a5a5u);
   CHECK(!status[0] && !status[1] && !status[2] && !status[3]);

   CHECK(!rsp_s2dex_done(status, 4, 0x12, 0xff));
   CHECK(status[1] == 0x12);
   CHECK(rsp_s2dex_done(status, 4, 0x12, 0xff));
   /* bits beside the mask stay, and a flag's are not kept */
   CHECK(!rsp_s2dex_done(status, 4, 0x3400, 0xff00));
   CHECK(status[1] == 0x3412);
   CHECK(!rsp_s2dex_done(status, 4, 0xff0056, 0xff));
   CHECK(status[1] == 0x3456);
   rsp_s2dex_set_status(status, 4, 7);
   CHECK(status[1] == 7 && !status[0] && !status[2] && !status[3]);
   /* no mask: nothing is asked */
   CHECK(rsp_s2dex_done(status, 0, 0, 0));

   for (place = 0; place < 0x10000; place += 3)
   {
      rsp_s2dex_set_status(status, place, place);
      CHECK(status[(place >> 2) & 3] == place);
      CHECK(rsp_s2dex_done(status, place, place, 0xffffffffu));
   }
   CHECK(words[0] == 0xa5a5a5a5u && words[5] == 0xa5a5a5a5u);

   /* a list: S2DEX 1.x's number, S2DEX2's, and a texture rectangle's halves */
   CHECK(rsp_s2dex_selects(0xb0000020u, 0) && !rsp_s2dex_selects(0xb0000020u, 1));
   CHECK(rsp_s2dex_selects(0x04000020u, 1) && !rsp_s2dex_selects(0x04000020u, 0));
   CHECK(!rsp_s2dex_selects(0xb4000000u, 0) && !rsp_s2dex_selects(0xe1000000u, 1));

   rsp_s2dex_reset_status(status);
   CHECK(rsp_s2dex_select(status, 0xe4083340u, 5, 0xb0010620u, 0xffff) == 0x06203340u);
   CHECK(status[2] == 5);
   CHECK(rsp_s2dex_select(status, 0xe4083340u, 5, 0xb0010620u, 0xffff) == 0);
   CHECK(rsp_s2dex_select(status, 0xe4083340u, 6, 0xb0010620u, 0xffff) == 0x06203340u);

   printf(failed ? "rsp s2dex: FAILED\n" : "rsp s2dex: ok\n");
   return failed != 0;
}
