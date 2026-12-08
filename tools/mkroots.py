import sys, os
names = ["ISRG_Root_X1", "ISRG_Root_X2", "GTS_Root_R1", "GTS_Root_R3", "GTS_Root_R4",
         "GlobalSign_Root_CA_-_R3", "GlobalSign_Root_CA_-_R6", "GlobalSign_ECC_Root_CA_-_R4", "GlobalSign_ECC_Root_CA_-_R5",
         "DigiCert_Global_Root_G2", "DigiCert_Global_Root_G3",
         "Amazon_Root_CA_1", "Amazon_Root_CA_2", "Amazon_Root_CA_3", "Amazon_Root_CA_4",
         "USERTrust_RSA_Certification_Authority", "USERTrust_ECC_Certification_Authority",
         "Sectigo_Public_Server_Authentication_Root_R46", "Sectigo_Public_Server_Authentication_Root_E46",
         "Go_Daddy_Root_Certificate_Authority_-_G2", "Starfield_Services_Root_Certificate_Authority_-_G2"]
d = "/usr/share/ca-certificates/mozilla/"
out = ["/* ca_roots.c: the root certificates NEos trusts for TLS, from Mozilla's\n"
       " * list (Ubuntu's ca-certificates): Let's Encrypt, Google, DigiCert, Amazon,\n"
       " * GlobalSign, Sectigo/USERTrust, GoDaddy, Starfield. Written by\n"
       " * tools/mkroots.py; edit that, not this. */\n",
       "const char neos_ca_roots[] =\n"]
used = []
for n in names:
    p = d + n + ".crt"
    if not os.path.exists(p):
        continue
    used.append(n)
    out.append(f"/* {n} */\n")
    for line in open(p).read().strip().splitlines():
        out.append(f'"{line}\\n"\n')
out.append(";\nconst unsigned neos_ca_roots_len = sizeof neos_ca_roots;\n")
open(sys.argv[1], "w").write("".join(out))
print(len(used), "roots:", " ".join(used))
