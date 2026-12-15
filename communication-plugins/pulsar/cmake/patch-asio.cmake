if(NOT DEFINED ASIO_SRC)
    message(FATAL_ERROR "ASIO_SRC is required")
endif()

set(verification "${ASIO_SRC}/asio/include/asio/ssl/impl/rfc2818_verification.ipp")
if(NOT EXISTS "${verification}")
    message(FATAL_ERROR "asio source was not populated: ${verification}")
endif()

file(READ "${verification}" text)

# asio-1-31-0 stays pinned because pulsar 3.6.0 still uses io_service and
# rfc2818_verification. OpenSSL 3.5+ makes asn1_string_st opaque, so the
# same file must use the 1.1 accessors instead of domain->data.
if(text MATCHES "ASN1_STRING_get0_data")
    return()
endif()
if(NOT text MATCHES "domain->type == V_ASN1_IA5STRING")
    message(FATAL_ERROR "asio rfc2818_verification.ipp has neither the OpenSSL 1.1 accessors nor the asio-1-31-0 field accesses")
endif()

set(original "${text}")

string(REPLACE
    "      ASN1_IA5STRING* domain = gen->d.dNSName;\n      if (domain->type == V_ASN1_IA5STRING && domain->data && domain->length)\n      {\n        const char* pattern = reinterpret_cast<const char*>(domain->data);\n        std::size_t pattern_length = domain->length;"
    "      ASN1_IA5STRING* domain = gen->d.dNSName;\n      if (domain\n          && ASN1_STRING_type(domain) == V_ASN1_IA5STRING\n          && ASN1_STRING_get0_data(domain)\n          && ASN1_STRING_length(domain))\n      {\n        const char* pattern = reinterpret_cast<const char*>(ASN1_STRING_get0_data(domain));\n        std::size_t pattern_length = static_cast<std::size_t>(ASN1_STRING_length(domain));"
    text "${text}")

string(REPLACE
    "      ASN1_OCTET_STRING* ip_address = gen->d.iPAddress;\n      if (ip_address->type == V_ASN1_OCTET_STRING && ip_address->data)\n      {\n        if (address.is_v4() && ip_address->length == 4)\n        {\n          ip::address_v4::bytes_type bytes = address.to_v4().to_bytes();\n          if (memcmp(bytes.data(), ip_address->data, 4) == 0)"
    "      ASN1_OCTET_STRING* ip_address = gen->d.iPAddress;\n      if (ip_address\n          && ASN1_STRING_type(ip_address) == V_ASN1_OCTET_STRING\n          && ASN1_STRING_get0_data(ip_address))\n      {\n        if (address.is_v4() && ASN1_STRING_length(ip_address) == 4)\n        {\n          ip::address_v4::bytes_type bytes = address.to_v4().to_bytes();\n          if (memcmp(bytes.data(), ASN1_STRING_get0_data(ip_address), 4) == 0)"
    text "${text}")

string(REPLACE
    "        else if (address.is_v6() && ip_address->length == 16)\n        {\n          ip::address_v6::bytes_type bytes = address.to_v6().to_bytes();\n          if (memcmp(bytes.data(), ip_address->data, 16) == 0)"
    "        else if (address.is_v6() && ASN1_STRING_length(ip_address) == 16)\n        {\n          ip::address_v6::bytes_type bytes = address.to_v6().to_bytes();\n          if (memcmp(bytes.data(), ASN1_STRING_get0_data(ip_address), 16) == 0)"
    text "${text}")

string(REPLACE
    "  X509_NAME* name = X509_get_subject_name(cert);\n  int i = -1;\n  ASN1_STRING* common_name = 0;\n  while ((i = X509_NAME_get_index_by_NID(name, NID_commonName, i)) >= 0)\n  {\n    X509_NAME_ENTRY* name_entry = X509_NAME_get_entry(name, i);\n    common_name = X509_NAME_ENTRY_get_data(name_entry);\n  }\n  if (common_name && common_name->data && common_name->length)\n  {\n    const char* pattern = reinterpret_cast<const char*>(common_name->data);\n    std::size_t pattern_length = common_name->length;"
    "  const X509_NAME* name = X509_get_subject_name(cert);\n  int i = -1;\n  const ASN1_STRING* common_name = 0;\n  while ((i = X509_NAME_get_index_by_NID(name, NID_commonName, i)) >= 0)\n  {\n    const X509_NAME_ENTRY* name_entry = X509_NAME_get_entry(name, i);\n    common_name = X509_NAME_ENTRY_get_data(name_entry);\n  }\n  if (common_name && ASN1_STRING_get0_data(common_name) && ASN1_STRING_length(common_name))\n  {\n    const char* pattern = reinterpret_cast<const char*>(ASN1_STRING_get0_data(common_name));\n    std::size_t pattern_length = static_cast<std::size_t>(ASN1_STRING_length(common_name));"
    text "${text}")

if(text STREQUAL original OR NOT text MATCHES "ASN1_STRING_get0_data")
    message(FATAL_ERROR "asio rfc2818_verification.ipp did not match the asio-1-31-0 field accesses")
endif()
if(text MATCHES "domain->data" OR text MATCHES "ip_address->data" OR text MATCHES "common_name->data")
    message(FATAL_ERROR "asio rfc2818_verification.ipp still reads ASN1_STRING fields")
endif()

file(WRITE "${verification}" "${text}")
