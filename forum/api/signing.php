<?php
/**
 * ECDSA P-256 response signing for the loader API.
 * The private key lives outside the forum docroot (keys/).
 */

function sc_signature_key_path()
{
    return dirname(__DIR__, 2).'/keys/loader_signing.pem';
}

function sc_der_ecdsa_to_raw($der)
{
    $length = strlen($der);
    if ($length < 8 || ord($der[0]) !== 0x30)
        return '';

    $pos = 1;
    $len = ord($der[$pos++]);
    if ($len & 0x80)
        $pos += ($len & 0x7f);

    $parts = array();
    for ($i = 0; $i < 2; ++$i)
    {
        if ($pos + 2 > $length || ord($der[$pos]) !== 0x02)
            return '';
        ++$pos;
        $len = ord($der[$pos++]);
        if ($len & 0x80)
        {
            $count = $len & 0x7f;
            if ($pos + $count > $length)
                return '';
            $len = 0;
            for ($j = 0; $j < $count; ++$j)
                $len = ($len << 8) | ord($der[$pos++]);
        }
        if ($pos + $len > $length)
            return '';
        $value = ltrim(substr($der, $pos, $len), "\0");
        $pos += $len;
        if (strlen($value) > 32)
            $value = substr($value, -32);
        $parts[] = str_pad($value, 32, "\0", STR_PAD_LEFT);
    }

    return $parts[0].$parts[1];
}

function sc_sign_body($body)
{
    static $key = null;
    static $loaded = false;
    if (!$loaded)
    {
        $loaded = true;
        $path = sc_signature_key_path();
        if (is_file($path))
        {
            $pem = file_get_contents($path);
            if ($pem !== false)
                $key = openssl_pkey_get_private($pem);
        }
    }
    if (!$key)
        return '';

    $der = '';
    if (!openssl_sign($body, $der, $key, OPENSSL_ALGO_SHA256))
        return '';
    $raw = sc_der_ecdsa_to_raw($der);
    return $raw === '' ? '' : base64_encode($raw);
}
