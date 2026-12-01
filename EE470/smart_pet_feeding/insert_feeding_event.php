<?php
require_once 'db.php';

if (isset($_GET['data'])) {
    $_GET += (array) json_decode(base64_decode($_GET['data']), true);
}

if (!isset($_GET['duration_s'], $_GET['ATE_g'], $_GET['code'])) {
    http_response_code(400);
    exit('Missing parameters. duration_s, ATE_g, and code are required.');
}

$duration_s = (int) $_GET['duration_s'];
$ate_g      = (float) $_GET['ATE_g'];
$code       = (int) $_GET['code'];

// Validate event code (-1 = REFILL, 1 = ATE) and matching duration_s
if (!in_array($code, [-1, 1], true)) {
    http_response_code(400);
    exit('Invalid code. Must be -1 (REFILL) or 1 (ATE).');
}

if (($code === -1 && $duration_s !== -1) || ($code === 1 && $duration_s < 0)) {
    http_response_code(400);
    exit('Invalid duration_s for the given code.');
}

$sql = "INSERT INTO FeedingEvents (duration_s, ATE_g, code) VALUES (?, ?, ?)";
$params = [
    $duration_s,
    $ate_g,
    $code
];

try {
    // event_id and timestamp use database defaults (AUTO_INCREMENT and CURRENT_TIMESTAMP)
    $pdo->prepare($sql)->execute($params);
    echo "Data inserted successfully.";
} catch (PDOException $e) {
    if ($e->getCode() == 23000) {
        echo "Duplicate entry: Already stored.";
    } else {
        http_response_code(500);
        echo "Database error: " . $e->getMessage();
    }
}
